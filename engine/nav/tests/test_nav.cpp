// Navigation: tiles of walkable ground from the terrain and what stands on
// it; paths around walls, up gentle slopes, never up cliffs or high steps,
// pulled straight; searches in bounded slices that wait for missing tiles.
#include "giant/nav/nav.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string>
#include <utility>

using namespace giant;
using namespace giant::nav;

namespace {

// Tiles of terrain over cells [x0, x1] x [z0, z1], heights from f(x, z).
world::Terrain ground(int x0, int x1, int z0, int z1, const std::function<float(double, double)>& f) {
    world::Terrain t;
    const u32 n = t.samples();
    const double s = t.spacing();
    for (int cz = z0; cz <= z1; ++cz) {
        for (int cx = x0; cx <= x1; ++cx) {
            world::Terrain::Heights h(usize{n} * n);
            for (u32 j = 0; j < n; ++j) {
                for (u32 i = 0; i < n; ++i) h[j * n + i] = f(cx * 64.0 + i * s, cz * 64.0 + j * s);
            }
            t.set({cx, cz}, std::move(h));
        }
    }
    return t;
}

float flat(double, double) { return 10.0f; }

Obstacle box(double x, double y, double z, float hx, float hy, float hz, float yaw_degrees = 0.0f) {
    Obstacle o;
    o.center = {x, y, z};
    o.half = {hx, hy, hz};
    o.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw_degrees));
    return o;
}

// The map's tiles over cells [x0, x1] x [z0, z1] and the ring around them
// (no ground there: the search looks over the edge, and finds nothing).
void build(NavMap& map, const world::Terrain& t, std::span<const Obstacle> obstacles, int x0, int x1, int z0, int z1) {
    for (int cz = z0 - 1; cz <= z1 + 1; ++cz) {
        for (int cx = x0 - 1; cx <= x1 + 1; ++cx) map.set_tile(build_tile({cx, cz}, t, obstacles, map.settings()));
    }
}

SearchState run(PathSearch& s) {
    for (int k = 0; k < 10000 && s.state() == SearchState::searching; ++k) s.advance(1u << 16);
    return s.state();
}

// Whether the path never passes within `r` of the box's footprint (yaw 0).
bool clear_of(const std::vector<DVec3>& path, const Obstacle& o, double r) {
    for (usize k = 1; k < path.size(); ++k) {
        for (int t = 0; t <= 100; ++t) {
            const DVec3 p = path[k - 1] + (path[k] - path[k - 1]) * (t / 100.0);
            if (std::fabs(p.x - o.center.x) < o.half.x + r && std::fabs(p.z - o.center.z) < o.half.z + r) return false;
        }
    }
    return true;
}

} // namespace

GIANT_TEST("nav: flat ground is all walkable at its height; no ground, none") {
    const world::Terrain t = ground(0, 0, 0, 0, flat);
    const NavTile tile = build_tile({0, 0}, t, {}, {});
    GIANT_CHECK(tile.walkable_count == k_nav_side * k_nav_side);
    GIANT_CHECK(tile.height[5] == 10.0f);
    const NavTile none = build_tile({3, 0}, t, {}, {});
    GIANT_CHECK(none.walkable_count == 0 && std::isnan(none.height[0]));
    GIANT_CHECK(none.version != tile.version);
    NavMap map;
    map.set_tile(tile);
    GIANT_CHECK(map.at(10.2, 30.7).built && map.at(10.2, 30.7).walkable && map.at(10.2, 30.7).height == 10.0f);
    GIANT_CHECK(!map.at(-0.1, 3.0).built && !map.at(64.0, 3.0).built);
    GIANT_CHECK(NavMap::cell_of_sample(-1, 0) == (world::CellCoord{-1, 0}) &&
                NavMap::cell_of_sample(-128, 127) == (world::CellCoord{-1, 0}) &&
                NavMap::cell_of_sample(-129, 128) == (world::CellCoord{-2, 1}));
}

GIANT_TEST("nav: slopes past the limit are walls; walls block, grown by the agent; low slabs are stood on") {
    // A ramp along x: gentle (20 degrees) for x < 32, a cliff (60) past it.
    const world::Terrain t = ground(0, 0, 0, 0, [](double x, double) {
        return static_cast<float>(x < 32.0 ? x * std::tan(0.35) : 32.0 * std::tan(0.35) + (x - 32.0) * std::tan(1.05));
    });
    const NavTile tile = build_tile({0, 0}, t, {}, {});
    GIANT_CHECK(tile.walkable[20 * k_nav_side + 20] == 1);  // x 10 m: gentle
    GIANT_CHECK(tile.walkable[20 * k_nav_side + 100] == 0); // x 50 m: a cliff
    const world::Terrain f = ground(0, 0, 0, 0, flat);
    const Obstacle wall = box(20.0, 11.5, 20.0, 0.2f, 1.5f, 5.0f);
    const Obstacle slab = box(40.0, 10.1, 40.0, 3.0f, 0.1f, 3.0f); // 0.2 m: a step up
    const Obstacle sign = box(40.0, 13.0, 50.0, 2.0f, 0.5f, 0.1f); // overhead: walked under
    const Obstacle obstacles[] = {wall, slab, sign};
    NavMap map;
    map.set_tile(build_tile({0, 0}, f, obstacles, {}));
    GIANT_CHECK(!map.at(20.0, 20.0).walkable);
    GIANT_CHECK(!map.at(20.45, 20.0).walkable); // within the agent's radius (0.35) of the wall's face
    GIANT_CHECK(map.at(20.8, 20.0).walkable);
    GIANT_CHECK(map.at(40.0, 40.0).walkable && std::fabs(map.at(40.0, 40.0).height - 10.2f) < 1e-4f);
    GIANT_CHECK(map.at(40.0, 50.0).walkable && map.at(40.0, 50.0).height == 10.0f);
    // A wall turned 90 degrees blocks across x.
    const Obstacle turned[] = {box(20.0, 11.5, 20.0, 0.2f, 1.5f, 5.0f, 90.0f)};
    NavMap other;
    other.set_tile(build_tile({0, 0}, f, turned, {}));
    GIANT_CHECK(!other.at(24.0, 20.0).walkable && other.at(20.0, 24.0).walkable);
}

GIANT_TEST("nav: a path goes around a wall, pulled straight, keeping clear of it") {
    const world::Terrain f = ground(0, 0, 0, 0, flat);
    const Obstacle wall = box(32.0, 11.5, 32.0, 0.2f, 1.5f, 10.0f);
    const Obstacle obstacles[] = {wall};
    NavMap map;
    build(map, f, obstacles, 0, 0, 0, 0);
    PathSearch open(map, {10.0, 10.0, 10.0}, {50.0, 10.0, 10.0});
    GIANT_CHECK(run(open) == SearchState::found);
    GIANT_CHECK(open.path().size() == 2); // nothing in the way: one straight line
    GIANT_CHECK(std::fabs(open.length() - 40.0) < 0.6);
    PathSearch around(map, {20.0, 10.0, 32.0}, {44.0, 10.0, 32.0});
    GIANT_CHECK(run(around) == SearchState::found);
    const std::vector<DVec3>& p = around.path();
    GIANT_CHECK(p.size() >= 3 && p.size() <= 5);
    GIANT_CHECK(clear_of(p, wall, 0.3));
    GIANT_CHECK(around.length() > 24.0 && around.length() < 24.0 + 2.0 * 10.6 + 2.0);
    GIANT_CHECK(std::fabs(p.front().x - 20.0) < 0.3 && std::fabs(p.back().x - 44.0) < 0.3 && p.back().y == 10.0);
}

GIANT_TEST("nav: no way up a cliff or a high step; an end off the ground snaps to it, or fails") {
    // A plateau 2 m up for x >= 32 (a sheer step), reachable by no ramp.
    const world::Terrain t = ground(0, 0, 0, 0, [](double x, double) { return x >= 32.0 ? 12.0f : 10.0f; });
    NavMap map;
    build(map, t, {}, 0, 0, 0, 0);
    PathSearch up(map, {10.0, 10.0, 10.0}, {50.0, 12.0, 10.0});
    GIANT_CHECK(run(up) == SearchState::failed && std::string(up.reason()) == "no way there");
    // A low box (0.6 m) cannot be stepped onto: walked around instead.
    const Obstacle crate = box(30.0, 10.3, 30.0, 0.5f, 0.3f, 5.0f);
    const Obstacle obstacles[] = {crate};
    NavMap flat_map;
    build(flat_map, ground(0, 0, 0, 0, flat), obstacles, 0, 0, 0, 0);
    PathSearch over(flat_map, {25.0, 10.0, 30.0}, {35.0, 10.0, 30.0});
    GIANT_CHECK(run(over) == SearchState::found && clear_of(over.path(), crate, 0.3));
    // Ends inside the crate snap out; ends far from ground fail.
    PathSearch snapped(flat_map, {30.0, 10.0, 30.0}, {40.0, 10.0, 30.0});
    GIANT_CHECK(run(snapped) == SearchState::found);
    GIANT_CHECK(std::fabs(snapped.path().front().x - 30.0) > 0.8);
    PathSearch inside(flat_map, {10.0, 10.0, 10.0}, {30.0, 10.0, 30.0}, {0.2f});
    GIANT_CHECK(run(inside) == SearchState::failed);
    PathSearch bad(flat_map, {std::nan(""), 0.0, 0.0}, {30.0, 10.0, 30.0});
    GIANT_CHECK(bad.advance(10) == SearchState::failed);
}

GIANT_TEST("nav: a search across tiles waits for each missing one, then goes on; budgets bound each slice") {
    const world::Terrain t = ground(0, 3, 0, 0, flat);
    NavMap map;
    build(map, t, {}, 0, 0, 0, 0);
    PathSearch s(map, {10.0, 10.0, 30.0}, {230.0, 10.0, 30.0});
    int built = 1;
    int slices = 0;
    while (s.state() != SearchState::found && s.state() != SearchState::failed && slices < 1000) {
        const SearchState st = s.advance(500);
        ++slices;
        GIANT_CHECK(s.nodes() <= 500u * static_cast<u32>(slices));
        if (st == SearchState::missing) {
            const world::CellCoord c = s.missing_tile();
            GIANT_CHECK(map.find(c) == nullptr);
            map.set_tile(build_tile(c, t, {}, map.settings()));
            ++built;
        }
    }
    GIANT_CHECK(s.state() == SearchState::found);
    GIANT_CHECK(built == 3); // the two cells on the way not built yet (the end's first), no more
    GIANT_CHECK(s.path().size() == 2 && std::fabs(s.length() - 220.0) < 0.6);
    // The end in a tile not built: waits for that one first.
    PathSearch far(map, {10.0, 10.0, 30.0}, {600.0, 10.0, 30.0});
    GIANT_CHECK(far.advance(10) == SearchState::missing && far.missing_tile() == (world::CellCoord{9, 0}));
    // Too far: gives up after max_nodes samples.
    SearchLimits small;
    small.max_nodes = 200;
    small.long_trip = std::numeric_limits<float>::infinity(); // (searched over the samples alone)
    PathSearch tired(map, {10.0, 10.0, 30.0}, {230.0, 10.0, 60.0}, small);
    for (int k = 0; k < 100 && tired.state() != SearchState::failed && tired.state() != SearchState::found; ++k) {
        tired.advance(64);
    }
    GIANT_CHECK(tired.state() == SearchState::failed);
}

GIANT_TEST("nav: enclosed, there is no way out; a gap lets it through") {
    const world::Terrain f = ground(0, 0, 0, 0, flat);
    // A pen of four walls around (32, 32), 8 m a side.
    std::vector<Obstacle> pen = {box(28.0, 11.0, 32.0, 0.2f, 1.0f, 4.2f), box(36.0, 11.0, 32.0, 0.2f, 1.0f, 4.2f),
                                 box(32.0, 11.0, 28.0, 4.2f, 1.0f, 0.2f), box(32.0, 11.0, 36.0, 4.2f, 1.0f, 0.2f)};
    NavMap closed;
    build(closed, f, pen, 0, 0, 0, 0);
    PathSearch out(closed, {32.0, 10.0, 32.0}, {10.0, 10.0, 10.0});
    GIANT_CHECK(run(out) == SearchState::failed);
    // A 2 m gate in the south wall.
    pen[2] = box(29.4, 11.0, 28.0, 1.6f, 1.0f, 0.2f);
    pen.push_back(box(34.6, 11.0, 28.0, 1.6f, 1.0f, 0.2f));
    NavMap gated;
    build(gated, f, pen, 0, 0, 0, 0);
    PathSearch through(gated, {32.0, 10.0, 32.0}, {10.0, 10.0, 10.0});
    GIANT_CHECK(run(through) == SearchState::found);
    bool via_gate = false;
    for (const DVec3& p : through.path()) via_gate = via_gate || (std::fabs(p.z - 28.0) < 1.5 && std::fabs(p.x - 32.0) < 1.2);
    for (usize k = 1; k < through.path().size(); ++k) {
        const DVec3 a = through.path()[k - 1], b = through.path()[k];
        if ((a.z - 28.0) * (b.z - 28.0) < 0.0) {
            const double x = a.x + (b.x - a.x) * (28.0 - a.z) / (b.z - a.z);
            via_gate = via_gate || std::fabs(x - 32.0) < 1.0;
        }
    }
    GIANT_CHECK(via_gate);
}

GIANT_TEST("nav: an end walled in fails at once, not after the whole map is searched; out of a big pen, the search finds out") {
    const world::Terrain f = ground(0, 1, 0, 1, flat);
    std::vector<Obstacle> pen = {box(28.0, 11.0, 32.0, 0.2f, 1.0f, 4.2f), box(36.0, 11.0, 32.0, 0.2f, 1.0f, 4.2f),
                                 box(32.0, 11.0, 28.0, 4.2f, 1.0f, 0.2f), box(32.0, 11.0, 36.0, 4.2f, 1.0f, 0.2f)};
    NavMap map;
    build(map, f, pen, 0, 1, 0, 1);
    PathSearch in(map, {100.0, 10.0, 100.0}, {32.0, 10.0, 32.0});
    GIANT_CHECK(run(in) == SearchState::failed);
    GIANT_CHECK(std::string(in.reason()).find("walled in") != std::string::npos && in.walled_in());
    // Looked at once the search is 4,096 samples in: the pen's inside, a few hundred more.
    GIANT_CHECK(in.nodes() == 4096 && in.work() < 6000);
    // A short way never pays for the look, and a long open one is pulled straight a line at a time.
    PathSearch near(map, {100.0, 10.0, 100.0}, {103.0, 10.0, 100.0});
    GIANT_CHECK(run(near) == SearchState::found && near.work() < 400);
    PathSearch open(map, {60.0, 10.0, 100.0}, {120.0, 10.0, 110.0});
    GIANT_CHECK(run(open) == SearchState::found && open.work() < 2000 && open.path().size() <= 3);
    GIANT_CHECK(std::fabs(open.length() - std::hypot(60.0, 10.0)) < 1.5);
    // From inside to inside: found.
    PathSearch within(map, {30.0, 10.0, 30.0}, {34.0, 10.0, 34.0});
    GIANT_CHECK(run(within) == SearchState::found);
    // A pen 40 m a side (past what is looked over at once): failed by the search itself.
    const std::vector<Obstacle> big = {box(44.0, 11.0, 64.0, 0.2f, 1.0f, 20.2f), box(84.0, 11.0, 64.0, 0.2f, 1.0f, 20.2f),
                                       box(64.0, 11.0, 44.0, 20.2f, 1.0f, 0.2f), box(64.0, 11.0, 84.0, 20.2f, 1.0f, 0.2f)};
    NavMap wide;
    build(wide, f, big, 0, 1, 0, 1);
    PathSearch far_in(wide, {10.0, 10.0, 10.0}, {64.0, 10.0, 64.0});
    GIANT_CHECK(far_in.advance(1u << 12) == SearchState::searching);
    GIANT_CHECK(run(far_in) == SearchState::failed);
    GIANT_CHECK(std::string(far_in.reason()).find("walled in") == std::string::npos && !far_in.walled_in());
    GIANT_CHECK(far_in.nodes() > 4096);

    // The look takes each move as the search would (into the sample it comes to): an end 0.4 m up,
    // reached only by a diagonal whose corner samples are 0.4 m down from where the move starts
    // (0.8 m down from the end), is not walled in.
    NavTile tile;
    tile.cell = {0, 0};
    tile.version = 77;
    tile.height.assign(usize{k_nav_side} * k_nav_side, 0.0f);
    tile.walkable.assign(usize{k_nav_side} * k_nav_side, 1);
    tile.walkable_count = k_nav_side * k_nav_side;
    const auto set = [&](int i, int j, bool walk, float h) {
        const usize k = static_cast<usize>(j) * k_nav_side + static_cast<usize>(i);
        if (tile.walkable[k] != 0 && !walk) --tile.walkable_count;
        tile.walkable[k] = walk ? 1 : 0;
        tile.height[k] = h;
    };
    set(50, 50, true, 0.4f);
    set(50, 51, true, -0.4f);
    set(51, 50, true, -0.4f);
    for (const auto& [i, j] : {std::pair{49, 49}, {49, 50}, {50, 49}, {49, 51}, {51, 49}}) set(i, j, false, 0.0f);
    for (int j = 0; j < 120; ++j) set(80, j, false, 0.0f); // a wall between: the search is thousands of samples in
    NavMap step;
    step.set_tile(tile);
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
            if (cx != 0 || cz != 0) step.set_tile(build_tile({cx, cz}, world::Terrain{}, {}, step.settings()));
        }
    }
    SearchLimits exact;
    exact.snap_distance = 0.0f;
    PathSearch up(step, {50.25, 0.0, 5.25}, {25.25, 0.4, 25.25}, exact);
    GIANT_CHECK(run(up) == SearchState::found);
    GIANT_CHECK(up.nodes() > 4096); // (so the look was taken)
}

GIANT_TEST("nav: with no terrain, a floor is the ground; walls on it block, a crate on it is stood on") {
    const world::Terrain t; // none
    const Obstacle floor = box(32.0, -0.5, 32.0, 20.0f, 0.5f, 20.0f);   // top at 0
    const Obstacle wall = box(32.0, 1.5, 32.0, 0.25f, 1.5f, 6.0f);      // on it
    const Obstacle slab = box(20.0, 0.1, 20.0, 1.0f, 0.1f, 1.0f);       // 0.2 m high
    const Obstacle under = box(50.0, -3.0, 50.0, 2.0f, 0.5f, 2.0f);     // a lower box, under the floor
    const Obstacle obstacles[] = {floor, wall, slab, under};
    const NavTile tile = build_tile({0, 0}, t, obstacles, {});
    NavMap map;
    map.set_tile(tile);
    GIANT_CHECK(map.at(15.0, 40.0).walkable && std::fabs(map.at(15.0, 40.0).height) < 1e-4f);
    GIANT_CHECK(!map.at(32.0, 32.0).walkable);           // the wall
    GIANT_CHECK(map.at(20.0, 20.0).walkable && std::fabs(map.at(20.0, 20.0).height - 0.2f) < 1e-4f); // the slab
    GIANT_CHECK(map.at(50.0, 50.0).walkable && std::fabs(map.at(50.0, 50.0).height) < 1e-4f); // the floor, not what is under it
    GIANT_CHECK(!map.at(5.0, 5.0).walkable && std::isnan(map.at(5.0, 5.0).height)); // off the floor
    PathSearch s(map, {24.0, 0.0, 32.0}, {40.0, 0.0, 32.0});
    for (int k = 0; k < 100 && s.state() == SearchState::searching; ++k) s.advance(1u << 16);
    GIANT_CHECK(s.state() == SearchState::found);
    GIANT_CHECK(clear_of(s.path(), wall, 0.3));
}

GIANT_TEST("nav: a tile rebuilt mid-search starts it again; a long path is made over calls, each bounded") {
    const world::Terrain t = ground(0, 2, 0, 0, flat);
    NavMap map;
    build(map, t, {}, 0, 2, 0, 0);
    PathSearch s(map, {60.0, 0.0, 32.0}, {190.0, 0.0, 32.0});
    s.advance(80);
    GIANT_CHECK(s.state() == SearchState::searching);
    // A wall across the start's tile now: the search must not walk through it.
    const Obstacle wall = box(62.0, 11.0, 32.0, 0.5f, 2.0f, 40.0f);
    const Obstacle walls[] = {wall};
    map.set_tile(build_tile({0, 0}, t, walls, map.settings()));
    GIANT_CHECK(run(s) == SearchState::failed); // the wall spans the tile (no way round inside the map)
    GIANT_CHECK(s.restarts() == 1);

    // A zig-zag of walls: a long path, made in slices no bigger than the budget (and one line's look).
    std::vector<Obstacle> zig;
    for (int k = 0; k < 9; ++k) {
        const double x = 8.0 + k * 20.0;
        zig.push_back(box(x, 11.0, k % 2 == 0 ? 26.0 : 38.0, 0.5f, 2.0f, 26.0f));
    }
    NavMap m2;
    build(m2, t, zig, 0, 2, 0, 0);
    PathSearch z(m2, {2.0, 0.0, 32.0}, {190.0, 0.0, 32.0});
    u64 worst = 0;
    for (int k = 0; k < 100000 && (z.state() == SearchState::searching); ++k) {
        const u64 before = z.work();
        z.advance(256);
        worst = std::max(worst, z.work() - before);
    }
    GIANT_CHECK(z.state() == SearchState::found);
    GIANT_CHECK(z.path().size() >= 10);
    GIANT_CHECK(worst <= 256 + 2 * 64 + 2);
}

GIANT_TEST("nav: far-off places fail; stacked low things are stood on whatever their order; an end waits for tiles within reach") {
    const world::Terrain t = ground(0, 1, 0, 0, flat);
    NavMap map;
    build(map, t, {}, 0, 0, 0, 0);
    PathSearch far(map, {1e20, 0.0, 0.0}, {10.0, 0.0, 10.0});
    GIANT_CHECK(far.advance(100) == SearchState::failed);

    const Obstacle a = box(20.0, 10.15, 20.0, 1.0f, 0.15f, 1.0f); // 10 to 10.3
    const Obstacle b = box(20.0, 10.5, 20.0, 1.0f, 0.15f, 1.0f);  // 10.35 to 10.65
    const Obstacle ab[] = {a, b};
    const Obstacle ba[] = {b, a};
    const NavTile t1 = build_tile({0, 0}, t, ab, {});
    const NavTile t2 = build_tile({0, 0}, t, ba, {});
    const usize k = 40 * k_nav_side + 40; // (20.25, 20.25)
    GIANT_CHECK(std::fabs(t1.height[k] - 10.65f) < 1e-4f && t1.height[k] == t2.height[k] && t1.walkable == t2.walkable);

    // An end at the edge of the built tile: the tile beyond is waited for.
    NavMap edge;
    edge.set_tile(build_tile({0, 0}, t, {}, {}));
    PathSearch s(edge, {63.5, 0.0, 30.0}, {10.0, 0.0, 30.0});
    GIANT_CHECK(s.advance(100) == SearchState::missing);
    GIANT_CHECK(s.missing_tile() == (world::CellCoord{1, 0}) || s.missing_tile().z != 0);
}

GIANT_TEST("nav: a search spent on max_nodes fails as too far, though one call's budget ran out first") {
    const world::Terrain t = ground(0, 0, 0, 0, flat);
    // The end walled in, in a pen too big to be seen closed at once (30 m a side).
    const Obstacle ring[] = {box(40.0, 11.0, 25.0, 15.3f, 2.0f, 0.3f), box(40.0, 11.0, 55.0, 15.3f, 2.0f, 0.3f),
                             box(25.0, 11.0, 40.0, 0.3f, 2.0f, 15.3f), box(55.0, 11.0, 40.0, 0.3f, 2.0f, 15.3f)};
    NavMap map;
    build(map, t, ring, 0, 0, 0, 0);
    SearchLimits limits;
    limits.max_nodes = 5000;
    PathSearch s(map, {10.0, 0.0, 10.0}, {40.0, 0.0, 40.0}, limits);
    GIANT_CHECK(s.advance(5000) == SearchState::searching); // the snaps took some of it
    while (s.state() == SearchState::searching) s.advance(5000);
    GIANT_CHECK(s.state() == SearchState::failed && std::string(s.reason()).find("too far") != std::string::npos);
}

GIANT_TEST("nav: water too deep to wade is swum at a cost: a path goes round a pond, reaches an end in it, and "
           "crosses a river; shallows are waded") {
    // A bowl 2 m deep and 12 m across its half width at (32, 32) in flat ground at 10 m, a pond in it to 9.6 m:
    // 1.2 m deep or more (too deep to wade) within about 3.5 m of the middle.
    const auto bowl = [](double x, double z) {
        const double r = std::hypot(x - 32.0, z - 32.0);
        return r < 12.0 ? static_cast<float>(10.0 - (1.0 + std::cos(3.14159265358979 * r / 12.0))) : 10.0f;
    };
    const world::Terrain t = ground(0, 0, 0, 0, bowl);
    world::Water pond;
    pond.name = "pond";
    pond.kind = world::WaterKind::lake;
    pond.level = 9.6f;
    pond.outline = {{16.0, 16.0}, {48.0, 16.0}, {48.0, 48.0}, {16.0, 48.0}};
    const std::vector<world::Water> waters{pond};
    NavMap dry, wet;
    dry.set_tile(build_tile({0, 0}, t, {}, dry.settings()));
    wet.set_tile(build_tile({0, 0}, t, {}, wet.settings(), waters));
    GIANT_CHECK(dry.at(32.0, 32.0).walkable && !dry.at(32.0, 32.0).deep && std::fabs(dry.at(32.2, 32.2).height - 8.0f) < 0.05f);
    // Deep: swum, over the bed.
    for (const auto& [x, z] : {std::pair{32.0, 32.0}, std::pair{34.5, 32.0}, std::pair{32.0, 29.5}}) {
        GIANT_CHECK(wet.at(x, z).walkable && wet.at(x, z).deep && wet.at(x, z).height == dry.at(x, z).height);
    }
    // Waded where it is shallow, walked beside it, and where the ground stands over the level.
    for (const auto& [x, z] : {std::pair{39.0, 32.0}, std::pair{32.0, 24.0}, std::pair{46.0, 46.0}, std::pair{5.0, 5.0}}) {
        GIANT_CHECK(wet.at(x, z).walkable && !wet.at(x, z).deep);
    }
    GIANT_CHECK(wet.find({0, 0})->walkable_count == dry.find({0, 0})->walkable_count);
    // Deeper wading allowed, or the pond hidden: no deep water.
    NavSettings tall;
    tall.wade_depth = 2.5f;
    NavMap waded, unseen;
    waded.set_tile(build_tile({0, 0}, t, {}, tall, waters));
    std::vector<world::Water> hidden = waters;
    hidden[0].visible = false;
    unseen.set_tile(build_tile({0, 0}, t, {}, wet.settings(), hidden));
    GIANT_CHECK(!waded.at(32.0, 32.0).deep && !unseen.at(32.0, 32.0).deep && unseen.at(32.0, 32.0).walkable);
    const auto ring = [&](NavMap& map, const world::Terrain& terrain) { // (the ring: no ground)
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) {
                if (cx != 0 || cz != 0) map.set_tile(build_tile({cx, cz}, terrain, {}, map.settings()));
            }
        }
    };
    ring(wet, t);
    ring(dry, t);
    // Across it: round the deep part, not through it; with no pond, straight.
    PathSearch across(wet, {20.0, 10.0, 32.0}, {44.0, 10.0, 32.0});
    GIANT_CHECK(run(across) == SearchState::found);
    bool through = false;
    for (usize k = 1; k < across.path().size(); ++k) {
        for (int s = 0; s <= 100; ++s) {
            const DVec3 p = across.path()[k - 1] + (across.path()[k] - across.path()[k - 1]) * (s / 100.0);
            through = through || std::hypot(p.x - 32.0, p.z - 32.0) < 3.0;
        }
    }
    GIANT_CHECK(across.path().size() >= 3 && !through);
    PathSearch straight(dry, {20.0, 10.0, 32.0}, {44.0, 10.0, 32.0});
    GIANT_CHECK(run(straight) == SearchState::found && straight.path().size() == 2);
    // To its middle: reached, the last stretch swum (a corner where it takes to the water).
    PathSearch in(wet, {20.0, 10.0, 32.0}, {32.0, 9.0, 32.0});
    GIANT_CHECK(run(in) == SearchState::found && in.path().size() >= 3);
    if (in.state() == SearchState::found) {
        GIANT_CHECK(std::hypot(in.path().back().x - 32.0, in.path().back().z - 32.0) < 0.5 &&
                    std::fabs(in.path().back().y - 8.0) < 0.05);
    }
    // And out of it from the middle.
    PathSearch out(wet, {32.0, 9.0, 32.0}, {5.0, 10.0, 5.0});
    GIANT_CHECK(run(out) == SearchState::found);
    // A river 2 m deep right across the tile, its banks sloping: no way round, so it is swum, the
    // banks under water no wall.
    const auto valley = [](double x, double) { return static_cast<float>(10.0 - std::clamp((8.0 - std::fabs(x - 32.0)) * 0.5, 0.0, 2.0)); };
    const world::Terrain v = ground(0, 0, 0, 0, valley);
    world::Water river;
    river.name = "river";
    river.kind = world::WaterKind::river;
    river.path = {{32.0, -40.0, 20.0f, 9.6f}, {32.0, 104.0, 20.0f, 9.6f}};
    NavMap banks;
    banks.set_tile(build_tile({0, 0}, v, {}, banks.settings(), std::vector<world::Water>{river}));
    ring(banks, v);
    GIANT_CHECK(banks.at(32.0, 20.0).deep && !banks.at(24.5, 20.0).deep && banks.at(10.0, 20.0).walkable);
    // A pontoon floating on it (far over the bed) is in a swimmer's way; a rock on the bed
    // far under one is not; a steep-sided hole in the bed is swum over (no slope, no step
    // between deep samples).
    const auto holed = [&](double x, double z) {
        return std::fabs(x - 32.0) < 1.5 && std::fabs(z - 50.0) < 1.5 ? 2.0f : valley(x, z);
    };
    const world::Terrain vh = ground(0, 0, 0, 0, holed);
    const std::vector<Obstacle> afloat{box(32.0, 9.7, 20.0, 2.0f, 0.3f, 2.0f), box(32.0, 8.2, 10.0, 1.0f, 0.2f, 1.0f)};
    NavMap things;
    things.set_tile(build_tile({0, 0}, vh, afloat, things.settings(), std::vector<world::Water>{river}));
    GIANT_CHECK(!things.at(32.0, 20.0).walkable && things.at(32.0, 10.0).deep && things.at(32.0, 30.0).deep);
    GIANT_CHECK(things.at(32.0, 50.0).deep && things.at(32.0, 50.0).height == 2.0f);
    ring(things, vh);
    PathSearch hole(things, {32.0, 9.0, 44.0}, {32.0, 9.0, 56.0});
    GIANT_CHECK(run(hole) == SearchState::found && hole.path().size() == 2);
    PathSearch over(banks, {10.0, 10.0, 32.0}, {54.0, 10.0, 32.0});
    GIANT_CHECK(run(over) == SearchState::found);
    if (over.state() == SearchState::found) {
        double length = 0.0;
        for (usize k = 1; k < over.path().size(); ++k) length += std::hypot(over.path()[k].x - over.path()[k - 1].x, over.path()[k].z - over.path()[k - 1].z);
        GIANT_CHECK(length < 46.0);
    }
}

namespace {

// Whether every corner of the path stands on walkable ground and each leg between two is clear
// (every half metre of it walkable).
bool walked(const NavMap& map, const std::vector<DVec3>& path) {
    for (usize k = 0; k < path.size(); ++k) {
        if (!map.at(path[k].x, path[k].z).walkable) return false;
        if (k == 0) continue;
        const double d = std::hypot(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z);
        const int steps = static_cast<int>(d / 0.25) + 1;
        for (int t = 0; t <= steps; ++t) {
            const DVec3 p = path[k - 1] + (path[k] - path[k - 1]) * (static_cast<double>(t) / steps);
            if (!map.at(p.x, p.z).walkable) return false;
        }
    }
    return true;
}

SearchLimits plain_limits() {
    SearchLimits l;
    l.long_trip = std::numeric_limits<float>::infinity();
    return l;
}

} // namespace

GIANT_TEST("nav: a long way is searched over the tiles' coarse maps, then only along that way: a wall far across "
           "the way costs a fraction of the samples, and the path is as good") {
    // 640 m x 384 m of flat ground, a wall across it at x = 400 from z = 0 up to a gap at its far end (z > 360).
    const world::Terrain t = ground(0, 9, 0, 5, flat);
    const Obstacle wall[] = {box(400.0, 11.0, 180.0, 0.5f, 2.0f, 180.0f)};
    NavMap map;
    build(map, t, wall, 0, 9, 0, 5);
    const DVec3 from{20.0, 10.0, 30.0}, to{620.0, 10.0, 30.0};
    PathSearch plain(map, from, to, plain_limits());
    GIANT_CHECK(run(plain) == SearchState::found && !plain.long_trip());
    PathSearch layered(map, from, to);
    GIANT_CHECK(run(layered) == SearchState::found && layered.long_trip());
    GIANT_CHECK(layered.coarse_nodes() > 0 && layered.corridor_tiles() > 0);
    GIANT_CHECK(walked(map, layered.path()));
    GIANT_CHECK(layered.length() < plain.length() * 1.05);
    GIANT_CHECK(layered.work() * 4 < plain.work());
    GIANT_CHECK(layered.nodes() * 4 < plain.nodes());
    // Each call bounded, as a short way's.
    PathSearch sliced(map, from, to);
    u64 before = 0;
    int calls = 0;
    while (sliced.state() == SearchState::searching && calls < 100000) {
        sliced.advance(512);
        GIANT_CHECK(sliced.work() - before <= 512 + 600); // (the last region or line looked along runs over)
        before = sliced.work();
        ++calls;
    }
    GIANT_CHECK(sliced.state() == SearchState::found && calls > 20);
    GIANT_CHECK(std::fabs(sliced.length() - layered.length()) < 1e-6);
    // A short way is searched as it was.
    PathSearch near(map, from, {60.0, 10.0, 60.0});
    GIANT_CHECK(run(near) == SearchState::found && !near.long_trip() && near.coarse_nodes() == 0);
}

GIANT_TEST("nav: a long way with no way there is known from the coarse maps: an end in a big pen, a start in one") {
    const world::Terrain t = ground(0, 7, 0, 1, flat);
    // A pen 40 m a side round (450, 64): too big for a short way's look round its end.
    const Obstacle pen[] = {box(450.0, 11.0, 44.0, 20.3f, 2.0f, 0.3f), box(450.0, 11.0, 84.0, 20.3f, 2.0f, 0.3f),
                            box(430.0, 11.0, 64.0, 0.3f, 2.0f, 20.3f), box(470.0, 11.0, 64.0, 0.3f, 2.0f, 20.3f)};
    NavMap map;
    build(map, t, pen, 0, 7, 0, 1);
    PathSearch in(map, {20.0, 10.0, 64.0}, {450.0, 10.0, 64.0});
    GIANT_CHECK(run(in) == SearchState::failed && in.long_trip());
    GIANT_CHECK(in.walled_in() && std::string(in.reason()).find("walled in") != std::string::npos);
    GIANT_CHECK(in.nodes() == 0 && in.work() < 4000); // no sample searched: the regions round the end closed
    PathSearch plain(map, {20.0, 10.0, 64.0}, {450.0, 10.0, 64.0}, plain_limits());
    GIANT_CHECK(run(plain) == SearchState::failed && plain.work() > in.work() * 20);
    // Out of the pen: the start's regions are all there is to look over.
    PathSearch out(map, {450.0, 10.0, 64.0}, {20.0, 10.0, 64.0});
    GIANT_CHECK(run(out) == SearchState::failed && out.long_trip() && out.nodes() == 0);
    GIANT_CHECK(std::string(out.reason()) == "no way there" && !out.walled_in());
    // A gap in the pen: found, through it.
    const Obstacle gapped[] = {box(450.0, 11.0, 44.0, 20.3f, 2.0f, 0.3f), box(450.0, 11.0, 84.0, 20.3f, 2.0f, 0.3f),
                               box(430.0, 11.0, 54.0, 0.3f, 2.0f, 10.3f), box(470.0, 11.0, 64.0, 0.3f, 2.0f, 20.3f)};
    NavMap open;
    build(open, t, gapped, 0, 7, 0, 1);
    PathSearch through(open, {20.0, 10.0, 64.0}, {450.0, 10.0, 64.0});
    GIANT_CHECK(run(through) == SearchState::found && through.long_trip() && walked(open, through.path()));
}

GIANT_TEST("nav: a long way waits for the tiles its coarse search reaches, few of them; a tile of its corridor "
           "rebuilt starts it again; too many tiles is too far") {
    const world::Terrain t = ground(0, 15, -3, 3, flat);
    NavMap map;
    map.set_tile(build_tile({0, 0}, t, {}, map.settings()));
    const DVec3 from{20.0, 10.0, 30.0}, to{1000.0, 10.0, 30.0};
    PathSearch s(map, from, to);
    int built = 0;
    for (int k = 0; k < 100000 && s.state() != SearchState::found && s.state() != SearchState::failed; ++k) {
        if (s.advance(4096) == SearchState::missing) {
            GIANT_CHECK(map.find(s.missing_tile()) == nullptr);
            map.set_tile(build_tile(s.missing_tile(), t, {}, map.settings()));
            ++built;
        }
    }
    GIANT_CHECK(s.state() == SearchState::found && s.long_trip());
    // The 16 cells of the row and the rows beside it its ends and corridor look into: not the 7 rows there are.
    GIANT_CHECK(built >= 15 && built <= 50);
    GIANT_CHECK(std::fabs(s.length() - 980.0) < 1.0 && s.path().size() == 2);

    // A wall put across the corridor once the coarse search is done: started again, and round it.
    PathSearch again(map, from, to);
    while (again.state() == SearchState::searching && again.corridor_tiles() == 0) again.advance(256);
    GIANT_CHECK(again.state() == SearchState::searching && again.corridor_tiles() > 0);
    const Obstacle wall[] = {box(500.0, 11.0, 30.0, 0.5f, 2.0f, 12.0f)};
    map.set_tile(build_tile({7, 0}, t, wall, map.settings()));
    for (int k = 0; k < 100000 && again.state() != SearchState::found && again.state() != SearchState::failed; ++k) {
        if (again.advance(4096) == SearchState::missing) map.set_tile(build_tile(again.missing_tile(), t, {}, map.settings()));
    }
    GIANT_CHECK(again.state() == SearchState::found && again.restarts() == 1);
    GIANT_CHECK(walked(map, again.path()) && again.length() > 981.0 && again.length() < 1000.0);

    // Too far: more tiles than it may read.
    SearchLimits few;
    few.max_long_tiles = 4;
    PathSearch far(map, from, to, few);
    GIANT_CHECK(run(far) == SearchState::failed && std::string(far.reason()).find("too far") != std::string::npos);
}

GIANT_TEST("nav: where a corridor's regions join by a move taken one way only, the way is searched over all the "
           "samples; regions are per block, split by walls inside it") {
    // West of a wall at i = 64 the ground is at 0, east of it at -0.2. One move crosses: the diagonal from
    // (63, 64) to (64, 65), its corners 0.3 up (a step from the west, too high from the east).
    NavTile tile;
    tile.cell = {0, 0};
    tile.version = 91;
    tile.height.assign(usize{k_nav_side} * k_nav_side, 0.0f);
    tile.walkable.assign(usize{k_nav_side} * k_nav_side, 1);
    const auto set = [&](int i, int j, bool walk, float h) {
        const usize k = static_cast<usize>(j) * k_nav_side + static_cast<usize>(i);
        tile.walkable[k] = walk ? 1 : 0;
        tile.height[k] = h;
    };
    for (int j = 0; j < static_cast<int>(k_nav_side); ++j) {
        set(64, j, false, 0.0f);
        for (int i = 65; i < static_cast<int>(k_nav_side); ++i) set(i, j, true, -0.2f);
    }
    set(64, 64, true, 0.3f);
    set(63, 65, true, 0.3f);
    set(64, 65, true, -0.2f);
    NavMap map;
    map.set_tile(tile); // (its coarse map made here)
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
            if (cx != 0 || cz != 0) map.set_tile(build_tile({cx, cz}, world::Terrain{}, {}, map.settings()));
        }
    }
    const NavTile& kept = *map.find({0, 0});
    GIANT_CHECK(kept.region.size() == usize{k_nav_side} * k_nav_side);
    GIANT_CHECK(kept.coarse_first[k_coarse_side * k_coarse_side] == kept.coarse.size());
    // Block (4, 4) holds the wall's column (its samples at i = 64): the crossing's two samples and the east
    // side's are apart from each other there.
    const usize b = 4 * k_coarse_side + 4;
    GIANT_CHECK(kept.coarse_first[b + 1] - kept.coarse_first[b] >= 2);
    GIANT_CHECK(kept.region[usize{64} * k_nav_side + 64] != kept.region[usize{65} * k_nav_side + 64]);
    GIANT_CHECK(kept.region[usize{10} * k_nav_side + 64] == 0 && kept.region[usize{10} * k_nav_side + 10] == 1);
    u32 samples = 0;
    for (const NavTile::Region& r : kept.coarse) samples += r.samples;
    GIANT_CHECK(samples == static_cast<u32>(std::count_if(kept.walkable.begin(), kept.walkable.end(), [](u8 w) { return w != 0; })));

    SearchLimits always;
    always.long_trip = 0.0f;
    always.snap_distance = 0.0f;
    // West to east: the move is taken, inside the corridor.
    PathSearch east(map, {10.25, 0.0, 32.25}, {50.25, 0.0, 32.25}, always);
    GIANT_CHECK(run(east) == SearchState::found && east.long_trip() && east.restarts() == 0);
    // East to west: the regions join, the samples do not; searched again without the corridor, to the same end
    // a short way's search comes to.
    PathSearch west(map, {50.25, 0.0, 32.25}, {10.25, 0.0, 32.25}, always);
    GIANT_CHECK(run(west) == SearchState::failed && !west.long_trip() && west.restarts() == 1);
    PathSearch plain(map, {50.25, 0.0, 32.25}, {10.25, 0.0, 32.25}, plain_limits());
    GIANT_CHECK(run(plain) == SearchState::failed && std::string(plain.reason()) == std::string(west.reason()));
    // Searched again so, its tile is watched from the first sample on (a wall put up then starts it again).
    PathSearch watched(map, {50.25, 0.0, 32.25}, {10.25, 0.0, 32.25}, always);
    for (int k = 0; k < 10000 && watched.restarts() == 0 && watched.state() == SearchState::searching; ++k) watched.advance(64);
    GIANT_CHECK(watched.restarts() == 1 && watched.state() == SearchState::searching);
    watched.advance(64);
    GIANT_CHECK(watched.tiles_read().count({0, 0}) == 1);

    // A block whose every sample stands alone (steps too high all round): 255 regions, the last two samples
    // sharing one, none left without (a walkable sample with no region would be no way's end).
    NavTile rough;
    rough.cell = {0, 0};
    rough.version = 92;
    rough.height.assign(usize{k_nav_side} * k_nav_side, 0.0f);
    rough.walkable.assign(usize{k_nav_side} * k_nav_side, 1);
    for (u32 j = 0; j < k_coarse_block; ++j) {
        for (u32 i = 0; i < k_coarse_block; ++i) rough.height[usize{j} * k_nav_side + i] = static_cast<float>(i % 2 + 2 * (j % 2));
    }
    build_coarse(rough, 0.4f);
    GIANT_CHECK(rough.coarse_first[1] - rough.coarse_first[0] == 255);
    bool all = true;
    for (u32 j = 0; j < k_coarse_block; ++j) {
        for (u32 i = 0; i < k_coarse_block; ++i) all = all && rough.region[usize{j} * k_nav_side + i] != 0;
    }
    GIANT_CHECK(all && rough.region[usize{15} * k_nav_side + 15] == 255 && rough.coarse[rough.coarse_first[0] + 254u].samples == 2);
}

namespace {

// How many corners of the path are reached by a link, and whether every leg walked is clear.
usize links_taken(const PathSearch& s) {
    usize n = 0;
    for (const u32 id : s.path_links()) n += id != k_no_link ? 1 : 0;
    return n;
}
bool walked_but_links(const NavMap& map, const PathSearch& s) {
    const std::vector<DVec3>& path = s.path();
    if (s.path_links().size() != path.size()) return false;
    for (usize k = 1; k < path.size(); ++k) {
        if (s.path_links()[k] != k_no_link) continue;
        if (!walked(map, {path[k - 1], path[k]})) return false;
    }
    return true;
}

} // namespace

GIANT_TEST("nav: a link is a move the ground does not give: over a wall one way, both ways when it says so, a corner at each end") {
    // 128 m x 128 m of flat ground, a wall right across it at x = 64.
    const world::Terrain t = ground(0, 1, 0, 1, flat);
    const Obstacle wall[] = {box(64.0, 11.0, 64.0, 0.5f, 2.0f, 80.0f)};
    NavMap map;
    build(map, t, wall, 0, 1, 0, 1);
    const DVec3 west{20.0, 10.0, 30.0}, east{110.0, 10.0, 100.0};
    PathSearch none(map, west, east);
    GIANT_CHECK(run(none) == SearchState::failed && map.links().empty() && !map.has_links());
    // One way, west to east, at z = 64.
    const u64 before = map.version();
    const Link over[] = {{{61.0, 10.0, 64.0}, {67.0, 10.0, 64.0}, false, 0.0f, 7}};
    GIANT_CHECK(map.set_links(over) == 1 && map.version() != before && map.has_links());
    PathSearch across(map, west, east);
    GIANT_CHECK(run(across) == SearchState::found);
    GIANT_CHECK(links_taken(across) == 1 && walked_but_links(map, across));
    const std::vector<DVec3>& path = across.path();
    usize at = 0;
    for (usize k = 0; k < path.size(); ++k) at = across.path_links()[k] != k_no_link ? k : at;
    GIANT_CHECK(at >= 1 && across.path_links()[at] == 7 && across.path_links()[0] == k_no_link);
    // The corners at its ends are the link's own samples.
    GIANT_CHECK(std::fabs(path[at - 1].x - 61.25) < 1e-6 && std::fabs(path[at - 1].z - 64.25) < 1e-6);
    GIANT_CHECK(std::fabs(path[at].x - 67.25) < 1e-6 && std::fabs(path[at].z - 64.25) < 1e-6);
    GIANT_CHECK(path.size() >= 4); // the start, the link's two ends, the end: nothing pulled straight through the wall
    // Not back: it is one way.
    PathSearch back(map, east, west);
    GIANT_CHECK(run(back) == SearchState::failed);
    // Both ways.
    const Link both[] = {{{61.0, 10.0, 64.0}, {67.0, 10.0, 64.0}, true, 0.0f, 9}};
    GIANT_CHECK(map.set_links(both) == 1);
    PathSearch back2(map, east, west);
    GIANT_CHECK(run(back2) == SearchState::found && links_taken(back2) == 1 && walked_but_links(map, back2));
    // An end inside the wall: never taken. Too long, both ends in one sample, not a place: left out.
    const Link bad[] = {{{64.0, 10.0, 64.0}, {67.0, 10.0, 64.0}, true, 0.0f, 1},
                        {{10.0, 10.0, 10.0}, {100.0, 10.0, 10.0}, true, 0.0f, 2},
                        {{10.0, 10.0, 10.0}, {10.1, 10.0, 10.1}, true, 0.0f, 3},
                        {{std::nan(""), 10.0, 10.0}, {12.0, 10.0, 10.0}, true, 0.0f, 4}};
    GIANT_CHECK(map.set_links(bad) == 1);
    PathSearch blocked(map, west, east);
    GIANT_CHECK(run(blocked) == SearchState::failed);
    // Of two links the cheaper is taken; a costly one is still taken where it is the only way.
    const Link two[] = {{{61.0, 10.0, 20.0}, {67.0, 10.0, 20.0}, false, 500.0f, 11}, {{61.0, 10.0, 120.0}, {67.0, 10.0, 120.0}, false, 0.0f, 12}};
    GIANT_CHECK(map.set_links(two) == 2);
    PathSearch cheap(map, west, {110.0, 10.0, 20.0});
    GIANT_CHECK(run(cheap) == SearchState::found && links_taken(cheap) == 1);
    for (const u32 id : cheap.path_links()) GIANT_CHECK(id == k_no_link || id == 12);
    GIANT_CHECK(map.set_links(std::span<const Link>(two, 1)) == 1);
    PathSearch costly(map, west, {110.0, 10.0, 20.0});
    GIANT_CHECK(run(costly) == SearchState::found && links_taken(costly) == 1);
    // The links changed under a search: it starts again and goes by the new ones.
    GIANT_CHECK(map.set_links(over) == 1);
    PathSearch live(map, west, east);
    live.advance(64);
    GIANT_CHECK(live.state() == SearchState::searching);
    GIANT_CHECK(map.set_links({}) == 0);
    GIANT_CHECK(run(live) == SearchState::failed && live.restarts() == 1);
    // Two links in a row (a ledge, then another): each its own corners.
    const Obstacle walls[] = {box(64.0, 11.0, 64.0, 0.5f, 2.0f, 80.0f), box(80.0, 11.0, 64.0, 0.5f, 2.0f, 80.0f)};
    NavMap twice;
    build(twice, t, walls, 0, 1, 0, 1);
    const Link hops[] = {{{62.5, 10.0, 64.0}, {65.5, 10.0, 64.0}, false, 0.0f, 1}, {{78.5, 10.0, 64.0}, {81.5, 10.0, 64.0}, false, 0.0f, 2}};
    GIANT_CHECK(twice.set_links(hops) == 2);
    PathSearch hop(twice, west, east);
    GIANT_CHECK(run(hop) == SearchState::found && links_taken(hop) == 2 && walked_but_links(twice, hop));
}

GIANT_TEST("nav: an end reached only by a link is not called walled in, however late the search comes to the link") {
    const world::Terrain t = ground(0, 1, 0, 1, flat);
    // A pen 8 m a side round (100, 64).
    const Obstacle pen[] = {box(100.0, 11.0, 60.0, 4.3f, 2.0f, 0.3f), box(100.0, 11.0, 68.0, 4.3f, 2.0f, 0.3f),
                            box(96.0, 11.0, 64.0, 0.3f, 2.0f, 4.3f), box(104.0, 11.0, 64.0, 0.3f, 2.0f, 4.3f)};
    NavMap map;
    build(map, t, pen, 0, 1, 0, 1);
    PathSearch shut(map, {20.0, 10.0, 64.0}, {100.0, 10.0, 64.0}, plain_limits());
    GIANT_CHECK(run(shut) == SearchState::failed && shut.walled_in());
    // In over the wall, by a link so costly that everything else is looked at first.
    const Link in[] = {{{94.0, 10.0, 64.0}, {98.0, 10.0, 64.0}, false, 5000.0f, 3}};
    GIANT_CHECK(map.set_links(in) == 1);
    PathSearch through(map, {20.0, 10.0, 64.0}, {100.0, 10.0, 64.0}, plain_limits());
    GIANT_CHECK(run(through) == SearchState::found && !through.walled_in() && links_taken(through) == 1);
    GIANT_CHECK(through.nodes() > 4096); // (so the look round the end ran, and went back over the link)
    // Out of the pen there is no link: the start's side is all there is.
    PathSearch out(map, {100.0, 10.0, 64.0}, {20.0, 10.0, 64.0}, plain_limits());
    GIANT_CHECK(run(out) == SearchState::failed);
}

GIANT_TEST("nav: a long way goes over a link: the coarse maps join its ends, and the corridor holds both") {
    // 384 m x 128 m, a wall right across at x = 200.
    const world::Terrain t = ground(0, 5, 0, 1, flat);
    const Obstacle wall[] = {box(200.0, 11.0, 64.0, 0.5f, 2.0f, 80.0f)};
    NavMap map;
    build(map, t, wall, 0, 5, 0, 1);
    const DVec3 west{20.0, 10.0, 30.0}, east{360.0, 10.0, 100.0};
    PathSearch none(map, west, east);
    GIANT_CHECK(run(none) == SearchState::failed && none.long_trip());
    // A jump over it, 12 m long, between two tiles' worth of blocks.
    const Link over[] = {{{194.0, 10.0, 90.0}, {206.0, 10.0, 90.0}, false, 0.0f, 21}};
    GIANT_CHECK(map.set_links(over) == 1);
    PathSearch across(map, west, east);
    GIANT_CHECK(run(across) == SearchState::found && across.long_trip() && across.corridor_tiles() > 0);
    GIANT_CHECK(links_taken(across) == 1 && walked_but_links(map, across));
    PathSearch plain(map, west, east, plain_limits());
    GIANT_CHECK(run(plain) == SearchState::found && links_taken(plain) == 1);
    GIANT_CHECK(across.length() < plain.length() * 1.05 && across.work() < plain.work() * 2);
    // Against a one-way link the coarse maps do not join: no way, known from them alone.
    PathSearch back(map, east, west);
    GIANT_CHECK(run(back) == SearchState::failed && back.restarts() == 0 && back.nodes() == 0);
    // A link whose far tile is not built: waited for, by the long way and the short.
    map.remove_tile({3, 1});
    PathSearch waits(map, west, east);
    GIANT_CHECK(run(waits) == SearchState::missing);
    PathSearch near(map, {180.0, 10.0, 90.0}, {194.0, 10.0, 90.0}, plain_limits());
    GIANT_CHECK(run(near) == SearchState::missing && near.missing_tile() == (world::CellCoord{3, 1}));
    map.set_tile(build_tile({3, 1}, t, wall, map.settings()));
    waits.advance(1u << 16); // (told its tile is there: it goes on)
    GIANT_CHECK(run(waits) == SearchState::found && links_taken(waits) == 1);
}

GIANT_TEST("nav: links on a long way count their cost and their direction in the coarse maps too; the same links set again start nothing over") {
    // 384 m x 128 m, a wall across at x = 200 with a gap at its far end (z > 110).
    const world::Terrain t = ground(0, 5, 0, 1, flat);
    const Obstacle wall[] = {box(200.0, 11.0, 50.0, 0.5f, 2.0f, 60.0f)};
    NavMap map;
    build(map, t, wall, 0, 5, 0, 1);
    const DVec3 west{20.0, 10.0, 20.0}, east{360.0, 10.0, 20.0};
    PathSearch round(map, west, east);
    GIANT_CHECK(run(round) == SearchState::found && round.long_trip() && links_taken(round) == 0);
    // A free link through the wall is taken; one that costs more than the way round is not, long way or short.
    const Link free_one[] = {{{196.0, 10.0, 20.0}, {204.0, 10.0, 20.0}, true, 0.0f, 5}};
    GIANT_CHECK(map.set_links(free_one) == 1);
    PathSearch through(map, west, east);
    GIANT_CHECK(run(through) == SearchState::found && links_taken(through) == 1 && through.length() < round.length() - 50.0);
    const Link dear[] = {{{196.0, 10.0, 20.0}, {204.0, 10.0, 20.0}, true, 2000.0f, 5}};
    GIANT_CHECK(map.set_links(dear) == 1);
    PathSearch long_way(map, west, east);
    GIANT_CHECK(run(long_way) == SearchState::found && long_way.long_trip() && links_taken(long_way) == 0);
    PathSearch plain(map, west, east, plain_limits());
    GIANT_CHECK(run(plain) == SearchState::found && links_taken(plain) == 0);
    GIANT_CHECK(std::fabs(long_way.length() - round.length()) < 1.0);
    // A one-way link against the trip: the long way goes round as if it were not there (no start over).
    const Link against[] = {{{204.0, 10.0, 20.0}, {196.0, 10.0, 20.0}, false, 0.0f, 6}};
    GIANT_CHECK(map.set_links(against) == 1);
    PathSearch past(map, west, east);
    GIANT_CHECK(run(past) == SearchState::found && past.restarts() == 0 && links_taken(past) == 0);
    GIANT_CHECK(past.work() < round.work() * 2);
    // The same links again: no version moves, a search running goes on; many changes do not fail it.
    const u64 version = map.version(), links_version = map.links_version();
    PathSearch live(map, west, east);
    live.advance(256);
    GIANT_CHECK(map.set_links(against) == 1 && map.version() == version && map.links_version() == links_version);
    live.advance(256);
    GIANT_CHECK(live.restarts() == 0);
    for (int k = 0; k < 40; ++k) {
        GIANT_CHECK(map.set_links(k % 2 == 0 ? std::span<const Link>(free_one) : std::span<const Link>(against)) == 1);
        live.advance(64);
    }
    GIANT_CHECK(run(live) == SearchState::found && live.restarts() >= 40);
    // The id that means "walked" is no link's: left out.
    const Link reserved[] = {{{196.0, 10.0, 20.0}, {204.0, 10.0, 20.0}, true, 0.0f, k_no_link}};
    GIANT_CHECK(map.set_links(reserved) == 0 && !map.has_links());
}

GIANT_TEST("nav: a link in cells below zero, searched a sample's work at a time, gives the path the whole search gives") {
    const world::Terrain t = ground(-2, -1, -2, -1, flat);
    const Obstacle wall[] = {box(-64.0, 11.0, -64.0, 0.5f, 2.0f, 80.0f)};
    NavMap map;
    build(map, t, wall, -2, -1, -2, -1);
    const Link over[] = {{{-67.0, 10.0, -64.2}, {-61.0, 10.0, -64.2}, false, 0.0f, 3}, {{-67.2, 10.0, -100.2}, {-61.2, 10.0, -100.2}, true, 1.0f, 4}};
    GIANT_CHECK(map.set_links(over) == 2);
    const DVec3 from{-110.0, 10.0, -30.0}, to{-20.0, 10.0, -70.0};
    PathSearch whole(map, from, to);
    GIANT_CHECK(run(whole) == SearchState::found && links_taken(whole) == 1 && walked_but_links(map, whole));
    PathSearch sliced(map, from, to);
    int calls = 0;
    while (sliced.state() == SearchState::searching && calls < 2000000) {
        sliced.advance(1);
        ++calls;
    }
    GIANT_CHECK(sliced.state() == SearchState::found && calls > 100);
    GIANT_CHECK(sliced.path().size() == whole.path().size() && sliced.path_links() == whole.path_links());
    for (usize k = 0; k < whole.path().size() && k < sliced.path().size(); ++k) GIANT_CHECK(sliced.path()[k] == whole.path()[k]);
    // From a link's own start to its own end: the link, and nothing else.
    PathSearch only(map, {-67.2, 10.0, -100.2}, {-61.2, 10.0, -100.2});
    GIANT_CHECK(run(only) == SearchState::found && only.path().size() == 2 && only.path_links()[1] == 4);
    // No links: every corner walked, one entry a corner.
    GIANT_CHECK(map.set_links({}) == 0);
    PathSearch none(map, from, {-100.0, 10.0, -100.0});
    GIANT_CHECK(run(none) == SearchState::found && none.path_links().size() == none.path().size() && links_taken(none) == 0);
}
