// Solids in the way (nav.h's Solid): houses walked into by their doorways,
// stairs and ramps walked up, caves walked through, rocks walked round.
#include "giant/nav/nav.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

using namespace giant;
using namespace giant::nav;

namespace {

struct Mesh final : Solid {
    std::vector<Vec3> corners;
    bool sheet = false;           // all of it, or
    usize one_sided = ~usize{0};  // ... what comes after so many corners
    usize triangles(const Vec3& lo, const Vec3& hi, float, std::vector<Vec3>& out) const override {
        const usize before = out.size();
        usize one = 0;
        for (usize t = 0; t + 2 < corners.size(); t += 3) {
            const Vec3 &a = corners[t], &b = corners[t + 1], &c = corners[t + 2];
            if (std::max({a.x, b.x, c.x}) < lo.x || std::min({a.x, b.x, c.x}) > hi.x || std::max({a.y, b.y, c.y}) < lo.y ||
                std::min({a.y, b.y, c.y}) > hi.y || std::max({a.z, b.z, c.z}) < lo.z || std::min({a.z, b.z, c.z}) > hi.z) {
                continue;
            }
            out.insert(out.end(), {a, b, c});
            if (!sheet && t < one_sided) one = out.size() - before;
        }
        return one;
    }
    // `faces`: which of its sides, bits -x +x -y +y -z +z.
    void box(const Vec3& lo, const Vec3& hi, u32 faces = 63) {
        const auto corner = [&](int i) { return Vec3{(i & 1) != 0 ? hi.x : lo.x, (i & 2) != 0 ? hi.y : lo.y, (i & 4) != 0 ? hi.z : lo.z}; };
        constexpr int k_faces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
        for (u32 f = 0; f < 6; ++f) {
            if ((faces >> f & 1u) == 0) continue;
            for (const int k : {0, 1, 2, 0, 2, 3}) corners.push_back(corner(k_faces[f][k]));
        }
    }
};

Obstacle placed(const std::shared_ptr<Mesh>& mesh, const DVec3& at, float yaw_degrees = 0.0f, const Vec3& scale = {1.0f, 1.0f, 1.0f}) {
    Vec3 lo = mesh->corners.front(), hi = lo;
    for (const Vec3& p : mesh->corners) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    Obstacle o;
    o.solid = mesh;
    o.origin = at;
    o.scale = scale;
    o.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw_degrees));
    const Vec3 m = (lo + hi) * 0.5f, c = rotate(o.rotation, Vec3{m.x * scale.x, m.y * scale.y, m.z * scale.z});
    o.center = at + DVec3{c.x, c.y, c.z};
    o.half = {std::fabs(scale.x) * (hi.x - lo.x) * 0.5f, std::fabs(scale.y) * (hi.y - lo.y) * 0.5f, std::fabs(scale.z) * (hi.z - lo.z) * 0.5f};
    return o;
}
DVec3 at(const Obstacle& o, const Vec3& p) {
    const Vec3 r = rotate(o.rotation, Vec3{p.x * o.scale.x, p.y * o.scale.y, p.z * o.scale.z});
    return o.origin + DVec3{r.x, r.y, r.z};
}

world::Terrain level(float height) {
    world::Terrain t;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) t.set({cx, cz}, world::Terrain::Heights(usize{t.samples()} * t.samples(), height));
    }
    return t;
}
void build(NavMap& map, const world::Terrain& t, std::span<const Obstacle> obstacles) {
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) map.set_tile(build_tile({cx, cz}, t, obstacles, map.settings()));
    }
}
SearchState run(PathSearch& s) {
    for (int k = 0; k < 10000 && s.state() == SearchState::searching; ++k) s.advance(1u << 16);
    return s.state();
}

// A house 6 x 5 m inside, 3 m high, walls `thick`, one doorway of `width` in its -z wall at `door` along x
// (0: none), its floor `floor` over its origin.
std::shared_ptr<Mesh> house(float width, float door, float thick, float floor = 0.1f) {
    auto m = std::make_shared<Mesh>();
    const float x = 3.0f, z = 2.5f, top = floor + 3.0f;
    m->box({-x - thick, -0.5f, -z - thick}, {x + thick, floor, z + thick});
    m->box({-x - thick, top, -z - thick}, {x + thick, top + 0.2f, z + thick});
    m->box({-x - thick, floor, z}, {x + thick, top, z + thick});
    m->box({-x - thick, floor, -z}, {-x, top, z});
    m->box({x, floor, -z}, {x + thick, top, z});
    if (width <= 0.0f) {
        m->box({-x - thick, floor, -z - thick}, {x + thick, top, -z});
    } else {
        m->box({-x - thick, floor, -z - thick}, {door - width * 0.5f, top, -z});
        m->box({door + width * 0.5f, floor, -z - thick}, {x + thick, top, -z});
        m->box({door - width * 0.5f, floor + 2.05f, -z - thick}, {door + width * 0.5f, top, -z});
    }
    return m;
}

// How near the path comes to the doorway's posts and the walls, seen in the house's own frame (its walls' outlines).
double nearest_wall(const std::vector<DVec3>& path, const Obstacle& o, float width, float door, float thick) {
    const Quat back = conjugate(o.rotation);
    double best = 1e9;
    const auto to_box = [](double px, double pz, double x0, double x1, double z0, double z1) {
        const double dx = std::max({x0 - px, 0.0, px - x1}), dz = std::max({z0 - pz, 0.0, pz - z1});
        return std::hypot(dx, dz);
    };
    for (usize k = 1; k < path.size(); ++k) {
        for (int t = 0; t <= 200; ++t) {
            const DVec3 p = path[k - 1] + (path[k] - path[k - 1]) * (t / 200.0) - o.origin;
            const Vec3 l = rotate(back, Vec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
            const double x = l.x / o.scale.x, z = l.z / o.scale.z;
            best = std::min({best, to_box(x, z, -3.0 - thick, door - width * 0.5, -2.5 - thick, -2.5), to_box(x, z, door + width * 0.5, 3.0 + thick, -2.5 - thick, -2.5),
                             to_box(x, z, -3.0 - thick, 3.0 + thick, 2.5, 2.5 + thick), to_box(x, z, -3.0 - thick, -3.0, -2.5, 2.5),
                             to_box(x, z, 3.0, 3.0 + thick, -2.5, 2.5)});
        }
    }
    return best;
}

} // namespace

GIANT_TEST("nav solids: a house is walked into by its doorway, however it stands on the samples; without one it is not") {
    const world::Terrain t = level(10.0f);
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> any(0.0f, 1.0f);
#ifdef NDEBUG
    constexpr int k_houses = 400;
#else
    constexpr int k_houses = 40;
#endif
    int narrow = 0, missed = 0, touched = 0;
    double nearest = 1e9;
    for (int k = 0; k < k_houses; ++k) {
        const float width = 0.9f + 0.7f * any(rng), thick = 0.1f + 0.4f * any(rng), door = -2.0f + 4.0f * any(rng);
        const DVec3 where{20.0 + 40.0 * static_cast<double>(any(rng)), 10.0, 20.0 + 40.0 * static_cast<double>(any(rng))};
        const float yaw = k % 3 == 0 ? 90.0f * static_cast<float>(k % 4) : 360.0f * any(rng);
        const Obstacle o = placed(house(width, door, thick), where, yaw, k % 5 == 0 ? Vec3{-1.0f, 1.0f, 1.0f} : Vec3{1.0f, 1.0f, 1.0f});
        NavMap map;
        build(map, t, std::span(&o, 1));
        PathSearch in(map, at(o, {0.0f, 0.1f, -9.0f}), at(o, {0.0f, 0.1f, 0.0f}));
        if (run(in) != SearchState::found) {
            ++missed;
            std::printf("  missed: width %.2f thick %.2f yaw %.1f (%s)\n", static_cast<double>(width), static_cast<double>(thick), static_cast<double>(yaw), in.reason());
            continue;
        }
        const double off = nearest_wall(in.path(), o, width, door, thick);
        nearest = std::min(nearest, off);
        touched += off < 0.2 ? 1 : 0;
        bool aside = false;
        for (const DVec3& p : in.path()) aside = aside || std::fabs(p.x / 0.5 - std::floor(p.x / 0.5) - 0.5) > 1e-6;
        narrow += aside ? 1 : 0;
        GIANT_CHECK_NEAR(in.path().back().y, 10.1, 1e-3);
        // Its walls whole: no way in, though it is ground.
        const Obstacle shut = placed(house(0.0f, 0.0f, thick), where, yaw);
        NavMap closed;
        build(closed, t, std::span(&shut, 1));
        PathSearch none(closed, at(shut, {0.0f, 0.1f, -9.0f}), at(shut, {0.0f, 0.1f, 0.0f}));
        GIANT_CHECK(run(none) == SearchState::failed);
    }
    std::printf("  %d houses: %d not walked into, %d beside the samples, %d nearer a wall than 0.2 m, the nearest %.2f m\n", k_houses, missed, narrow, touched, nearest);
    GIANT_CHECK(missed == 0);
    GIANT_CHECK(touched == 0);
}

GIANT_TEST("nav solids: up a flight of stairs to a floor on its footing, not onto a crate; under an awning, round a rock") {
    const world::Terrain t = level(10.0f);
    // The house's floor 1.2 m up, a flight of six steps before its door (none: no way in).
    for (const bool stairs : {true, false}) {
        auto m = house(1.2f, 0.0f, 0.2f, 1.2f);
        if (stairs) {
            for (int k = 0; k < 6; ++k) {
                const float z = -2.7f - 0.3f * static_cast<float>(6 - k);
                m->box({-1.0f, -0.2f, z}, {1.0f, 0.2f * static_cast<float>(k + 1), -2.7f});
            }
        }
        for (int turn = 0; turn < 12; ++turn) {
            const Obstacle o = placed(m, {31.3, 10.0, 30.1}, 30.0f * static_cast<float>(turn));
            NavMap map;
            build(map, t, std::span(&o, 1));
            PathSearch in(map, at(o, {0.0f, 0.0f, -9.0f}), at(o, {0.0f, 1.2f, 0.0f}));
            run(in);
            GIANT_CHECK((in.state() == SearchState::found) == stairs);
            if (in.state() != SearchState::found) {
                if (stairs) std::printf("  turned %d: %s\n", 30 * turn, in.reason());
                continue;
            }
            GIANT_CHECK_NEAR(in.path().back().y, 11.2, 1e-3);
        }
    }
    // A crate: its top is nobody's ground, and an end asked for on it is found beside it.
    auto crate = std::make_shared<Mesh>();
    crate->box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
    const Obstacle c = placed(crate, {30.0, 10.0, 30.0}, 20.0f);
    NavMap map;
    build(map, t, std::span(&c, 1));
    PathSearch to(map, {20.0, 10.0, 30.0}, {30.0, 11.0, 30.0});
    GIANT_CHECK(run(to) == SearchState::found);
    if (to.state() == SearchState::found) GIANT_CHECK_NEAR(to.path().back().y, 10.0, 1e-3);
    // A rock 8 m wide, with an underside and without: no ground within it. An awning on nothing: ground under it.
    for (const u32 faces : {63u, 63u & ~4u}) {
        auto rock = std::make_shared<Mesh>();
        rock->box({-4.0f, -1.0f, -4.0f}, {4.0f, 5.0f, 4.0f}, faces);
        const Obstacle r = placed(rock, {30.0, 10.0, 30.0}, 10.0f);
        NavMap round;
        build(round, t, std::span(&r, 1));
        GIANT_CHECK(!round.sample(60, 60).walkable && round.sample(44, 60).walkable);
        PathSearch past(round, {20.0, 10.0, 30.0}, {40.0, 10.0, 30.0});
        GIANT_CHECK(run(past) == SearchState::found && past.length() > 20.5);
    }
    auto awning = std::make_shared<Mesh>();
    awning->box({-4.0f, 2.5f, -4.0f}, {4.0f, 2.5f, 4.0f}, 8u);
    const Obstacle a = placed(awning, {30.0, 10.0, 30.0}, 10.0f);
    NavMap under;
    build(under, t, std::span(&a, 1));
    GIANT_CHECK(under.sample(60, 60).walkable);
}

GIANT_TEST("nav solids: a cave where there is no ground is walked on its floor, in by its mouth, past its bends") {
    // Terrain with a hole; a ramp down from its edge into a winding tunnel (rough, its outside not there), one
    // open end, 40 m long, under the hole's far side.
    world::Terrain t = level(10.0f);
    t.remove({1, 0});
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> any(-0.06f, 0.06f);
    auto cave = std::make_shared<Mesh>();
    constexpr int k_along = 120, k_round = 24;
    std::vector<Vec3> ring;
    for (int i = 0; i <= k_along; ++i) {
        const float u = 50.0f * static_cast<float>(i) / k_along;
        const float bend = 6.0f * std::sin(0.15f * u), down = -std::min(4.0f, 0.4f * u);
        for (int j = 0; j < k_round; ++j) {
            const float v = 6.2831853f * static_cast<float>(j) / k_round;
            // (Its floor flat, 1 m under its middle.)
            const float y = std::max(-1.0f, 2.0f * std::sin(v));
            ring.push_back({u, down + 1.0f + y + any(rng), bend + 2.0f * std::cos(v) + any(rng)});
        }
    }
    for (int i = 0; i < k_along; ++i) {
        for (int j = 0; j < k_round; ++j) {
            const Vec3 &p = ring[static_cast<usize>(i * k_round + j)], &q = ring[static_cast<usize>(i * k_round + (j + 1) % k_round)];
            const Vec3 &r = ring[static_cast<usize>((i + 1) * k_round + j)], &s = ring[static_cast<usize>((i + 1) * k_round + (j + 1) % k_round)];
            cave->corners.insert(cave->corners.end(), {p, q, r, q, s, r}); // (seen from within)
        }
    }
    const Obstacle o = placed(cave, {63.5, 10.0, 32.0});
    NavMap map;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 3; ++cx) map.set_tile(build_tile({cx, cz}, t, std::span(&o, 1), map.settings()));
    }
    PathSearch in(map, {50.0, 10.0, 32.0}, at(o, {45.0f, -4.0f, 6.0f * std::sin(0.15f * 45.0f)}));
    GIANT_CHECK(run(in) == SearchState::found);
    if (in.state() != SearchState::found) {
        std::printf("  %s\n", in.reason());
        return;
    }
    GIANT_CHECK_NEAR(in.path().back().y, 6.0, 0.15);
    for (const DVec3& p : in.path()) {
        const double u = p.x - 63.5;
        if (u > 1.0) GIANT_CHECK(std::fabs(p.z - 32.0 - 6.0 * std::sin(0.15 * u)) < 1.7);
    }
}

GIANT_TEST("nav solids: a tile of very many triangles is built in good time") {
    const world::Terrain t = level(10.0f);
    // A bumpy ground of a mesh over the tile with 60 houses, each wall in small triangles.
    auto m = std::make_shared<Mesh>();
    constexpr int k_grid = 320;
    const auto p = [](int i, int j) {
        const float x = 64.0f * static_cast<float>(i) / k_grid, z = 64.0f * static_cast<float>(j) / k_grid;
        return Vec3{x, 0.15f * std::sin(x) * std::cos(1.3f * z) + 0.2f, z};
    };
    for (int j = 0; j < k_grid; ++j) {
        for (int i = 0; i < k_grid; ++i) {
            for (const Vec3& q : {p(i, j), p(i, j + 1), p(i + 1, j), p(i + 1, j), p(i, j + 1), p(i + 1, j + 1)}) m->corners.push_back(q);
        }
    }
    std::vector<Obstacle> all{placed(m, {0.0, 10.0, 0.0})};
    for (int k = 0; k < 60; ++k) {
        auto h = house(1.0f, 0.0f, 0.2f);
        auto fine = std::make_shared<Mesh>();
        for (usize c = 0; c < h->corners.size(); c += 3) {
            const Vec3 a = h->corners[c], u = (h->corners[c + 1] - a) * (1.0f / 8.0f), v = (h->corners[c + 2] - a) * (1.0f / 8.0f);
            for (int i = 0; i < 8; ++i) {
                for (int j = 0; j < 8 - i; ++j) {
                    const Vec3 q = a + u * static_cast<float>(i) + v * static_cast<float>(j);
                    fine->corners.insert(fine->corners.end(), {q, q + u, q + v});
                    if (i + j < 7) fine->corners.insert(fine->corners.end(), {q + u, q + u + v, q + v});
                }
            }
        }
        all.push_back(placed(fine, {4.0 + 8.0 * (k % 8), 10.2, 4.0 + 8.0 * (k / 8)}, 17.0f * static_cast<float>(k)));
    }
    usize triangles = 0;
    for (const Obstacle& o : all) triangles += static_cast<const Mesh&>(*o.solid).corners.size() / 3;
    const auto start = std::chrono::steady_clock::now();
    const NavTile tile = build_tile({0, 0}, t, all, {});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("  %zu triangles, %u of %u samples walked, %zu asides, %.1f ms\n", triangles, tile.walkable_count, k_nav_side * k_nav_side, tile.asides.size(), ms);
    GIANT_CHECK(tile.walkable_count > 6000);
#ifdef NDEBUG
    GIANT_CHECK(ms < 2000.0);
#endif
}

GIANT_TEST("nav solids: what stands on the edge of two tiles is as it is within one") {
    const world::Terrain t = level(10.0f);
    // Doorways of every width at and round the tiles' edges, both ways round.
    int lost = 0, all = 0;
    for (const float yaw : {0.0f, 90.0f, 33.0f}) {
        for (double x = 63.0; x <= 65.0; x += 0.13) {
            for (const float width : {0.85f, 0.95f, 1.1f, 1.3f}) {
                const Obstacle o = placed(house(width, 0.0f, 0.2f), {x, 10.0, 30.1}, yaw);
                NavMap map;
                build(map, t, std::span(&o, 1));
                PathSearch in(map, at(o, {0.0f, 0.1f, -9.0f}), at(o, {0.0f, 0.1f, 0.0f}));
                ++all;
                if (run(in) == SearchState::found) continue;
                ++lost;
                std::printf("  lost: %.2f wide at x %.2f turned %.0f (%s)\n", static_cast<double>(width), x, static_cast<double>(yaw), in.reason());
            }
        }
    }
    std::printf("  %d of %d doorways lost\n", lost, all);
    GIANT_CHECK(lost == 0);
    // A crate, a rock (with an underside and without), a wall of planks, a rock of two pieces one in the other:
    // an end in it is found beside it, wherever it stands.
    for (const double x : {30.0, 63.0, 64.0, 64.2, 65.0}) {
        const auto beside = [&](const char* what, const std::shared_ptr<Mesh>& m, const DVec3& to) {
            const Obstacle o = placed(m, {x, 10.0, 30.0});
            NavMap map;
            build(map, t, std::span(&o, 1));
            PathSearch s(map, {x - 14.0, 10.0, 30.0}, to + DVec3{x, 10.0, 30.0});
            if (run(s) != SearchState::found) std::printf("  %s at %.1f: %s\n", what, x, s.reason());
            GIANT_CHECK(s.state() == SearchState::found && std::fabs(s.path().back().y - 10.0) < 0.01);
        };
        auto crate = std::make_shared<Mesh>();
        crate->box({-1.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
        beside("crate", crate, {0.0, 0.0, 0.0});
        beside("crate's top", crate, {0.0, 1.0, 0.0});
        for (const u32 faces : {63u, 63u & ~4u}) {
            auto rock = std::make_shared<Mesh>();
            rock->box({-3.0f, -1.0f, -3.0f}, {3.0f, 4.0f, 3.0f}, faces);
            beside("rock", rock, {-2.6, 0.0, 0.0});
        }
        auto planks = std::make_shared<Mesh>();
        for (int k = 0; k < 15; ++k) planks->box({-5.0f, 0.2f * static_cast<float>(k), -0.25f}, {5.0f, 0.2f * static_cast<float>(k + 1), 0.25f});
        beside("planks", planks, {0.0, 0.0, 0.0});
        auto two = std::make_shared<Mesh>();
        two->box({-4.0f, -1.0f, -4.0f}, {4.0f, 3.0f, 4.0f});
        two->box({-3.5f, 2.0f, -3.5f}, {3.5f, 5.0f, 3.5f});
        beside("two rocks", two, {-3.0, 0.0, 0.0});
    }
}

GIANT_TEST("nav solids: a kerb is stepped over up to a step and no higher; a high floor solid from both sides is climbed to") {
    const world::Terrain t = level(10.0f);
    for (const float high : {0.3f, 0.39f, 0.41f, 0.43f, 0.449f, 0.6f}) {
        auto kerb = std::make_shared<Mesh>();
        kerb->box({-200.0f, -0.5f, -0.05f}, {200.0f, high, 0.05f});
        const Obstacle o = placed(kerb, {30.0, 10.0, 30.1});
        NavMap map;
        build(map, t, std::span(&o, 1));
        PathSearch over(map, {30.0, 10.0, 25.0}, {30.0, 10.0, 35.0});
        GIANT_CHECK((run(over) == SearchState::found) == (high < 0.4f));
    }
    for (const bool sheet : {false, true}) {
        for (const float floor : {1.2f, 2.2f}) {
            auto m = house(1.2f, 0.0f, 0.2f, floor);
            m->sheet = sheet;
            const int steps = static_cast<int>(std::ceil(floor / 0.2f)) - 1;
            for (int k = 0; k < steps; ++k) m->box({-1.0f, -0.2f, -2.7f - 0.3f * static_cast<float>(steps - k)}, {1.0f, 0.2f * static_cast<float>(k + 1), -2.7f});
            const Obstacle o = placed(m, {31.3, 10.0, 30.1}, 40.0f);
            NavMap map;
            build(map, t, std::span(&o, 1));
            PathSearch in(map, at(o, {0.0f, 0.0f, -9.0f}), at(o, {0.0f, floor, 0.0f}));
            GIANT_CHECK(run(in) == SearchState::found);
            if (in.state() == SearchState::found) GIANT_CHECK_NEAR(in.path().back().y, 10.0 + static_cast<double>(floor), 0.01);
            else std::printf("  floor %.1f, both sides %d: %s\n", static_cast<double>(floor), sheet ? 1 : 0, in.reason());
        }
    }
}

GIANT_TEST("nav solids: one goes to where was asked in a room, not to the ground beside its wall; walled in is told of") {
    const world::Terrain t = level(10.0f);
    // A hall 16 x 6 m over the edge of two tiles, its door in the first; its roof one sheet, so that within the
    // second tile nothing tells its floor from ground nobody gets to.
    const auto hall = [](bool door) {
        auto m = std::make_shared<Mesh>();
        m->box({-8.2f, -0.5f, -3.2f}, {8.2f, 3.0f, -3.0f});
        m->box({-8.2f, -0.5f, 3.0f}, {8.2f, 3.0f, 3.2f});
        m->box({8.0f, -0.5f, -3.0f}, {8.2f, 3.0f, 3.0f});
        if (door) {
            m->box({-8.2f, -0.5f, -3.0f}, {-8.0f, 3.0f, -0.6f});
            m->box({-8.2f, -0.5f, 0.6f}, {-8.0f, 3.0f, 3.0f});
        } else {
            m->box({-8.2f, -0.5f, -3.0f}, {-8.0f, 3.0f, 3.0f});
        }
        m->box({-8.2f, 3.0f, -3.2f}, {8.2f, 3.2f, 3.2f}, 8);
        return m;
    };
    const Obstacle open = placed(hall(true), {64.0, 10.0, 30.0}), shut = placed(hall(false), {64.0, 10.0, 30.0});
    NavMap map;
    build(map, t, std::span<const Obstacle>(&open, 1));
    int beside = 0, asked = 0;
    for (double x = 65.0; x < 71.6; x += 0.5) {
        for (double z = 27.5; z < 32.6; z += 0.5) {
            for (const bool out : {false, true}) {
                PathSearch s(map, out ? DVec3{x, 10.0, z} : DVec3{50.0, 10.0, 30.0}, out ? DVec3{50.0, 10.0, 30.0} : DVec3{x, 10.0, z});
                ++asked;
                if (run(s) != SearchState::found) {
                    ++beside;
                    continue;
                }
                const DVec3 e = out ? s.path().front() : s.path().back();
                beside += std::hypot(e.x - x, e.z - z) < 0.8 ? 0 : 1;
            }
        }
    }
    std::printf("  %d of %d ends beside the hall\n", beside, asked);
    GIANT_CHECK(beside == 0);
    // The door's tile not built anew yet: who waits for it is told that the end is closed in.
    NavMap half;
    build(half, t, std::span<const Obstacle>(&shut, 1));
    half.set_tile(build_tile({1, 0}, t, std::span<const Obstacle>(&open, 1), half.settings()));
    PathSearch s(half, {90.0, 10.0, 30.0}, {69.9, 10.0, 30.0});
    GIANT_CHECK(run(s) == SearchState::failed && s.walled_in());
    half.set_tile(build_tile({0, 0}, t, std::span<const Obstacle>(&open, 1), half.settings()));
    PathSearch again(half, {90.0, 10.0, 30.0}, {69.9, 10.0, 30.0});
    GIANT_CHECK(run(again) == SearchState::found && !again.walled_in());
}

GIANT_TEST("nav solids: a room of single sheets drawn from both sides is a room whichever way its floor's sheet looks") {
    const world::Terrain t = level(10.0f);
    for (const u32 floor : {4u, 8u}) {
        for (const double x : {32.0, 64.0}) {
            auto m = house(1.0f, 0.0f, 0.2f, 0.0f);
            m->corners.erase(m->corners.begin(), m->corners.begin() + 72); // (its floor and roof)
            m->box({-3.2f, 0.1f, -2.7f}, {3.2f, 0.1f, 2.7f}, floor);
            m->box({-3.2f, 3.0f, -2.7f}, {3.2f, 3.0f, 2.7f}, 8);
            m->sheet = true;
            const Obstacle o = placed(m, {x, 10.0, 30.0});
            NavMap map;
            build(map, t, std::span<const Obstacle>(&o, 1));
            PathSearch s(map, at(o, {0.0f, 0.0f, -9.0f}), at(o, {1.0f, 0.1f, 1.0f}));
            GIANT_CHECK(run(s) == SearchState::found && at(o, {}).z - 2.0 < s.path().back().z);
        }
    }
}

GIANT_TEST("nav solids: a closed stage beside a pane drawn from both sides is got up on by its stairs") {
    const world::Terrain t = level(10.0f);
    for (const float bottom : {-0.5f, -0.01f, 0.0f, 0.01f}) {
        for (const double x : {32.0, 64.0}) {
            for (const float top : {1.2f, 2.2f, 3.0f}) {
                auto m = std::make_shared<Mesh>();
                m->box({-4.0f, bottom, -4.0f}, {4.0f, top, 4.0f});
                const int steps = static_cast<int>(std::lround(top / 0.2f));
                for (int k = 0; k < steps; ++k) m->box({-1.0f, bottom, -4.0f - 0.3f * static_cast<float>(steps - k)}, {1.0f, 0.2f * static_cast<float>(k + 1), -4.0f});
                m->one_sided = m->corners.size();
                m->box({6.0f, 0.0f, -1.0f}, {6.02f, 2.0f, 1.0f});
                const Obstacle o = placed(m, {x, 10.0, 40.0});
                NavMap map;
                build(map, t, std::span<const Obstacle>(&o, 1));
                PathSearch s(map, {x, 10.0, 25.0}, {x + 0.1, 10.0 + static_cast<double>(top), 40.1});
                GIANT_CHECK(run(s) == SearchState::found && std::fabs(s.path().back().y - 10.0 - static_cast<double>(top)) < 0.01);
            }
        }
    }
}

GIANT_TEST("nav solids: one beside a wall indoors is on the floor, not on the roof over the wall, with no terrain about") {
    const world::Terrain none;
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> any(0.0, 1.0);
    int lost = 0, asked = 0;
    for (int n = 0; n < 6; ++n) {
        Obstacle slab;
        slab.center = {32.0, 9.75, 32.0};
        slab.half = {40.0f, 0.25f, 40.0f};
        const Obstacle all[] = {placed(house(1.0f, 0.0f, 0.2f, 0.12f), {32.0 + 4.0 * any(rng), 10.0, 30.0 + 4.0 * any(rng)}, static_cast<float>(360.0 * any(rng))), slab};
        NavMap map;
        build(map, none, all);
        const DVec3 out = at(all[0], {0.0f, 0.0f, -7.0f});
        for (float x = -2.7f; x < 2.75f; x += 0.3f) {
            for (float z = -2.2f; z < 2.25f; z += 0.4f) {
                const DVec3 in = at(all[0], {x, 0.12f, z});
                PathSearch go(map, in, out), come(map, out, in);
                asked += 2;
                lost += (run(go) == SearchState::found ? 0 : 1) + (run(come) == SearchState::found ? 0 : 1);
            }
        }
    }
    std::printf("  %d of %d ways lost\n", lost, asked);
    GIANT_CHECK(lost == 0);
}

GIANT_TEST("nav solids: a door opened between a search's two goes is gone through") {
    const world::Terrain t = level(10.0f);
    const auto hall = [](bool door) {
        auto m = std::make_shared<Mesh>();
        m->box({-8.2f, -0.5f, -3.2f}, {8.2f, 3.0f, -3.0f});
        m->box({-8.2f, -0.5f, 3.0f}, {8.2f, 3.0f, 3.2f});
        m->box({8.0f, -0.5f, -3.0f}, {8.2f, 3.0f, 3.0f});
        m->box({-8.2f, -0.5f, -3.0f}, {-8.0f, 3.0f, door ? -0.6f : 3.0f});
        if (door) m->box({-8.2f, -0.5f, 0.6f}, {-8.0f, 3.0f, 3.0f});
        m->box({-8.2f, 3.0f, -3.2f}, {8.2f, 3.2f, 3.2f}, 8);
        return m;
    };
    const Obstacle open = placed(hall(true), {64.0, 10.0, 30.0}), shut = placed(hall(false), {64.0, 10.0, 30.0});
    const DVec3 to{69.9, 10.0, 30.0};
    int moments = 0, beside = 0;
    for (int after = 1; after < 200; ++after) {
        NavMap map;
        build(map, t, std::span<const Obstacle>(&shut, 1));
        map.set_tile(build_tile({1, 0}, t, std::span<const Obstacle>(&open, 1), map.settings()));
        PathSearch s(map, {50.0, 10.0, 30.0}, to);
        for (int k = 0; k < after && s.state() == SearchState::searching; ++k) s.advance(256);
        if (s.state() != SearchState::searching) break;
        map.set_tile(build_tile({0, 0}, t, std::span<const Obstacle>(&open, 1), map.settings()));
        ++moments;
        const bool found = run(s) == SearchState::found;
        beside += found && std::hypot(s.path().back().x - to.x, s.path().back().z - to.z) < 0.8 ? 0 : 1;
    }
    GIANT_CHECK(moments > 5 && beside == 0);
}

GIANT_TEST("nav solids: one standing beside a flight of stairs starts on the ground, not on the stairs beside it") {
    const world::Terrain t = level(10.0f);
    auto m = std::make_shared<Mesh>();
    m->box({-4.0f, -0.5f, -4.0f}, {4.0f, 2.2f, 4.0f});
    for (int k = 0; k < 11; ++k) m->box({-1.0f, -0.5f, -4.0f - 0.3f * static_cast<float>(11 - k)}, {1.0f, 0.2f * static_cast<float>(k + 1), -4.0f});
    for (const float yaw : {0.0f, 31.0f, 77.0f}) {
        const Obstacle o = placed(m, {32.1, 10.0, 40.2}, yaw);
        NavMap map;
        build(map, t, std::span<const Obstacle>(&o, 1));
        for (float z = -7.0f; z < -4.4f; z += 0.1f) {
            for (const float x : {-1.36f, 1.36f, -1.5f, 1.5f}) {
                PathSearch s(map, at(o, {x, 0.0f, z}), at(o, {0.0f, 2.2f, 0.0f}));
                GIANT_CHECK(run(s) == SearchState::found && s.path().front().y < 10.41);
            }
        }
    }
}
