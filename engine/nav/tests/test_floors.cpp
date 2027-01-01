// Floors (nav.h's NavTile::floors): storeys over storeys, bridges walked over and under, caves under a hill.
#include "giant/core/text_files.h"
#include "giant/nav/nav.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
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


struct Box {
    Vec3 lo, hi;
};
// Boxes put together, as one mesh and as what a walk is checked against.
struct Built {
    std::vector<Box> boxes;
    Obstacle o;
    void box(const Vec3& lo, const Vec3& hi) { boxes.push_back({lo, hi}); }
    void place(const DVec3& where, float yaw) {
        auto m = std::make_shared<Mesh>();
        for (const Box& b : boxes) m->box(b.lo, b.hi);
        o = placed(m, where, yaw);
    }
    // The same as pieces of a kit, each a box of its own.
    std::vector<Obstacle> pieces() const {
        std::vector<Obstacle> out;
        for (const Box& b : boxes) {
            Obstacle& p = out.emplace_back();
            p.center = at(o, (b.lo + b.hi) * 0.5f);
            p.rotation = o.rotation;
            p.half = (b.hi - b.lo) * 0.5f;
        }
        return out;
    }
    // A wall along x or z, `door` (its middle) `width` wide in it, 2.1 m high.
    void wall(Vec3 lo, Vec3 hi, bool along_x, float door, float width) {
        const auto part = [&](float from, float to, float bottom) {
            Vec3 a = lo, b = hi;
            (along_x ? a.x : a.z) = from;
            (along_x ? b.x : b.z) = to;
            a.y = bottom;
            box(a, b);
        };
        part(along_x ? lo.x : lo.z, door - width * 0.5f, lo.y);
        part(door + width * 0.5f, along_x ? hi.x : hi.z, lo.y);
        part(door - width * 0.5f, door + width * 0.5f, lo.y + 2.1f);
    }
};
constexpr float k_storey = 3.0f, k_slab = 0.25f, k_floor = 0.1f;
float floor_at(int storey) { return k_floor + k_storey * static_cast<float>(storey); }
// 10 x 8 m inside, a flight of stairs from each storey to the next (up along x by the +z wall, all one over the
// other), a wall at x 2 with a doorway between the two rooms of each. In by a doorway at x -2 of the -z wall.
Built tower(int storeys) {
    Built b;
    const float x = 5.0f, z = 4.0f, w = 0.2f;
    b.box({-x - w, -0.6f, -z - w}, {x + w, k_floor, z + w});
    for (int n = 0; n < storeys; ++n) {
        const float y = floor_at(n), top = y + k_storey - k_slab;
        if (n == 0) b.wall({-x - w, y, -z - w}, {x + w, top, -z}, true, -2.0f, 1.0f);
        else b.box({-x - w, y, -z - w}, {x + w, top, -z});
        b.box({-x - w, y, z}, {x + w, top, z + w});
        b.box({-x - w, y, -z}, {-x, top, z});
        b.box({x, y, -z}, {x + w, top, z});
        b.wall({2.0f, y, -z}, {2.15f, top, 2.6f}, false, -1.0f, 1.0f);
        if (n + 1 == storeys) {
            b.box({-x - w, top, -z - w}, {x + w, y + k_storey, z + w});
            continue;
        }
        // The next one's slab, open over the stairs.
        b.box({-x - w, top, -z - w}, {x + w, y + k_storey, 2.6f});
        b.box({-x - w, top, 2.6f}, {-3.5f, y + k_storey, z + w});
        b.box({1.3f, top, 2.6f}, {x + w, y + k_storey, z + w});
        for (int k = 0; k < 16; ++k) {
            const float up = y + k_storey * static_cast<float>(k + 1) / 16.0f, from = -3.5f + 0.3f * static_cast<float>(k);
            b.box({from, up - 0.22f, 2.6f}, {from + 0.3f, up, z});
        }
    }
    return b;
}

// Walks `path` as one would, a tenth of a metre at a time on whatever is within a step and a tread under it: how far it gets
// (1: to the end, at the end's height) without a wall, a drop or a step too high. `ground`: there is some, at 0.
double walked(const std::vector<DVec3>& path, const Built& b, bool ground, std::string* why = nullptr) {
    const Quat back = conjugate(b.o.rotation);
    const auto local = [&](const DVec3& p) {
        const DVec3 d = p - b.o.origin;
        return rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
    };
    if (path.empty()) return 0.0;
    double all = 0.0, done = 0.0;
    for (usize k = 1; k < path.size(); ++k) all += std::hypot(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z);
    float h = local(path[0]).y;
    const auto told = [&](const char* what, const Vec3& l) {
        if (why != nullptr) *why = std::string(what) + " at " + std::to_string(l.x) + ", " + std::to_string(l.y) + ", " + std::to_string(l.z) + " (height " + std::to_string(h) + ")";
        return all > 0.0 ? std::min(done / all, 0.999) : 0.0;
    };
    for (usize k = 1; k < path.size(); ++k) {
        const double way = std::hypot(path[k].x - path[k - 1].x, path[k].z - path[k - 1].z);
        const int parts = std::max(1, static_cast<int>(std::ceil(way / 0.1)));
        for (int q = 1; q <= parts; ++q) {
            const Vec3 l = local(path[k - 1] + (path[k] - path[k - 1]) * (static_cast<double>(q) / parts));
            float on = ground ? static_cast<float>(-b.o.origin.y) : -1e9f;
            if (on > h + 0.6f) on = -1e9f;
            for (const Box& x : b.boxes) {
                const bool over = l.x >= x.lo.x && l.x <= x.hi.x && l.z >= x.lo.z && l.z <= x.hi.z;
                if (over && x.hi.y <= h + 0.6f) on = std::max(on, x.hi.y);
            }
            if (on < h - 0.6f) return told("a drop", l);
            h = on;
            for (const Box& x : b.boxes) {
                const float dx = std::max({x.lo.x - l.x, 0.0f, l.x - x.hi.x}), dz = std::max({x.lo.z - l.z, 0.0f, l.z - x.hi.z});
                if (std::hypot(dx, dz) < 0.2f && x.hi.y > h + 0.6f && x.lo.y < h + 1.7f) return told("a wall", l);
            }
            done += way / parts;
        }
    }
    if (std::fabs(h - local(path.back()).y) > 0.3f) return told("another floor", local(path.back()));
    return 1.0;
}

} // namespace

GIANT_TEST("nav floors: any room of a house of two to six storeys is walked to from any other, at every angle, over the tiles' edges") {
    std::mt19937 rng(5);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const std::string asked = giant::environment_path("GIANT_FLOOR_HOUSES").string();
    const int houses = !asked.empty() ? std::atoi(asked.c_str()) : 30;
    int ways = 0, lost = 0, badly = 0, told = 0;
    double slowest = 0.0;
    usize most_floors = 0;
    const world::Terrain t = level(0.0f);
    for (int n = 0; n < houses; ++n) {
        const int storeys = 2 + n % 5;
        Built b = tower(storeys);
        const float yaw = n % 4 == 0 ? static_cast<float>(90 * (n / 4 % 4)) : static_cast<float>(any(0.0, 360.0));
        b.place({any(-12.0, 76.0), 0.0, any(-12.0, 76.0)}, yaw);
        NavMap map;
        const auto begun = std::chrono::steady_clock::now();
        const bool kit = n % 2 != 0;
        build(map, t, kit ? b.pieces() : std::vector<Obstacle>{b.o});
        slowest = std::max(slowest, std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count());
        for (const auto& [c, tile] : map.tiles()) most_floors = std::max(most_floors, tile.floors.size());
        const auto somewhere = [&]() {
            if (rng() % 6 == 0) return at(b.o, {static_cast<float>(any(-9.0, 9.0)), 0.0f, static_cast<float>(any(-9.0, -6.0))});
            const float y = floor_at(static_cast<int>(rng() % static_cast<u32>(storeys)));
            return rng() % 2 == 0 ? at(b.o, {static_cast<float>(any(-4.4, 1.4)), y, static_cast<float>(any(-3.4, 2.0))})
                                  : at(b.o, {static_cast<float>(any(2.7, 4.4)), y, static_cast<float>(any(-3.4, 2.0))});
        };
        for (int w = 0; w < 12; ++w) {
            const DVec3 from = somewhere(), to = somewhere();
            PathSearch s(map, from, to);
            ++ways;
            std::string why;
            if (run(s) != SearchState::found) {
                ++lost;
                why = s.reason();
            } else if (std::fabs(s.path().back().y - to.y) > 0.3 || std::fabs(s.path().front().y - from.y) > 0.3) {
                ++badly;
                why = "ends on another floor";
            } else if (walked(s.path(), b, true, &why) < 1.0) {
                ++badly;
            }
            if (!why.empty() && told++ < 12) {
                std::printf("  house %d%s (%d storeys, yaw %.1f, at %.2f %.2f) %.1f,%.1f,%.1f to %.1f,%.1f,%.1f: %s\n", n, kit ? " (kit)" : "", storeys, static_cast<double>(yaw), b.o.origin.x, b.o.origin.z, from.x, from.y, from.z, to.x, to.y, to.z, why.c_str());
            }
        }
    }
    std::printf("  %d of %d ways lost, %d not as walked; %zu floors at most, the slowest map %.0f ms\n", lost, ways, badly, most_floors, slowest * 1e3);
    // (A straight stretch between two samples' middles may brush a doorpost or a slab's edge by a hand's width: walked
    // round, as test_mesh_collision's people do.)
    GIANT_CHECK(lost == 0 && badly * 50 <= ways);
}

GIANT_TEST("nav floors: a way comes off a flight of stairs at its foot, not over the side of its second tread") {
    std::mt19937 rng(8);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    int ways = 0, over = 0;
    for (int n = 0; n < 120; ++n) {
        Built b = tower(2);
        // (Drawn one by one: in which order a call's arguments are is the compiler's choice.)
        const double x = any(20.0, 44.0), z = any(20.0, 44.0), turned = any(0.0, 360.0);
        b.place({x, 0.0, z}, static_cast<float>(turned));
        NavMap map;
        build(map, t, std::vector<Obstacle>{b.o});
        for (const float to_z : {-2.0f, 2.0f}) {
            PathSearch s(map, at(b.o, {-1.0f, floor_at(1), -2.0f}), at(b.o, {0.5f, floor_at(0), to_z}));
            GIANT_CHECK(run(s) == SearchState::found);
            ++ways;
            const auto local = [&](const DVec3& p) {
                const DVec3 d = p - b.o.origin;
                return rotate(conjugate(b.o.rotation), Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
            };
            for (usize k = 1; k < s.path().size(); ++k) {
                const Vec3 a = local(s.path()[k - 1]), c = local(s.path()[k]);
                if (!(a.z > 2.6f) || c.z > 2.6f) continue; // (the treads: 0.3 m each from x -3.5 on, their open side at z 2.6)
                const float over_at = a.x + (c.x - a.x) * (a.z - 2.6f) / (a.z - c.z);
                over += over_at > -3.2f ? 1 : 0;
            }
        }
    }
    std::printf("  %d of %d ways over the side of a higher tread\n", over, ways);
    // (A line pulled straight may still pass a hand's width over it: 4 of 100, over 1400 ways. 28 before such sides were shut.)
    GIANT_CHECK(over * 10 <= ways);
}

GIANT_TEST("nav floors: a bridge is walked over and under, at any angle") {
    std::mt19937 rng(8);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    int lost = 0, badly = 0, ways = 0;
    for (int n = 0; n < 24; ++n) {
        // 3 m wide, 24 m of deck 4 m up, a flight of stairs at each end; a storey of its own over the road under it.
        Built b;
        b.box({-12.0f, 3.7f, -1.5f}, {12.0f, 4.0f, 1.5f});
        for (int k = 0; k < 20; ++k) {
            const float up = 0.2f * static_cast<float>(k + 1), x = 0.3f * static_cast<float>(20 - k);
            b.box({-12.0f - x, 0.0f, -1.5f}, {-11.7f - x, up, 1.5f});
            b.box({11.7f + x, 0.0f, -1.5f}, {12.0f + x, up, 1.5f});
        }
        const double mx = any(0.0, 64.0), mz = any(0.0, 64.0), turned = any(0.0, 360.0); // (one by one: the order of arguments is the compiler's)
        b.place({mx, 0.0, mz}, n % 6 == 0 ? static_cast<float>(90 * (n / 6)) : static_cast<float>(turned));
        NavMap map;
        build(map, t, n % 2 != 0 ? b.pieces() : std::vector<Obstacle>{b.o});
        const auto go = [&](const Vec3& from, const Vec3& to, double least, double most) {
            PathSearch s(map, at(b.o, from), at(b.o, to));
            ++ways;
            if (run(s) != SearchState::found) {
                ++lost;
                return;
            }
            double longest = 0.0;
            for (usize k = 1; k < s.path().size(); ++k) longest += std::hypot(s.path()[k].x - s.path()[k - 1].x, s.path()[k].z - s.path()[k - 1].z);
            std::string why;
            if (std::fabs(s.path().back().y - static_cast<double>(to.y)) > 0.3 || longest < least || longest > most || walked(s.path(), b, true, &why) < 1.0) {
                if (badly++ < 6) std::printf("  bridge %d: %.1f m, %s\n", n, longest, why.c_str());
            }
        };
        const auto along = [&] { return static_cast<float>(any(-10.0, 10.0)); };
        const float x = along();
        go({x, 4.0f, 0.0f}, {x, 0.0f, 0.0f}, 12.0, 80.0);                  // from it to right under it: down its stairs and back
        go({x, 0.0f, 0.0f}, {along(), 4.0f, 0.5f}, 12.0, 80.0);            // and up
        go({along(), 0.0f, -8.0f}, {along(), 0.0f, 8.0f}, 15.0, 30.0);     // along the road under it
        go({along(), 4.0f, -0.8f}, {along(), 4.0f, 0.8f}, 0.0, 25.0);      // along the deck
        go({-20.0f, 0.0f, 0.0f}, {along(), 4.0f, 0.0f}, 8.0, 40.0);
    }
    std::printf("  %d of %d ways lost, %d not as walked\n", lost, ways, badly);
    GIANT_CHECK(lost == 0 && badly * 50 <= ways);
}

GIANT_TEST("nav floors: a cave under a hill is walked in under the ground one walks over it on") {
    std::mt19937 rng(4);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    int lost = 0, badly = 0, ways = 0;
    // (Of closed boxes; a hall of 1,000 m2 of a single shell, solid from both sides; and with its ceiling begun only well in, under the
    // terrain; and standing on a plane that goes on under the whole of it.)
    for (int n = 0; n < 48; ++n) {
        const int make = n / 12;
        const float half = make == 1 ? 34.0f : 14.0f, deep = make == 1 ? 38.0f : 24.0f, side_z = make == 1 ? 20.0f : 6.0f;
        const float yaw = n % 4 == 0 ? static_cast<float>(90 * (n / 4)) : static_cast<float>(any(0.0, 360.0));
        const DVec3 mouth{any(10.0, 54.0), 0.0, any(10.0, 54.0)};
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw)), back = conjugate(turn);
        // The hill: from the mouth on (its own +x) up to 9 m, at the slope of stairs; no ground in the mouth itself.
        world::Terrain t;
        for (int cz = -2; cz <= 2; ++cz) {
            for (int cx = -2; cx <= 2; ++cx) {
                const usize side = t.samples();
                world::Terrain::Heights h(side * side);
                for (usize j = 0; j < side; ++j) {
                    for (usize i = 0; i < side; ++i) {
                        const double x = world::k_cell_size * (cx + static_cast<double>(i) / static_cast<double>(side)), z = world::k_cell_size * (cz + static_cast<double>(j) / static_cast<double>(side));
                        const Vec3 l = rotate(back, Vec3{static_cast<float>(x - mouth.x), 0.0f, static_cast<float>(z - mouth.z)});
                        const float up = std::clamp(0.6f * std::min(l.x, half - std::fabs(l.z)), 0.0f, 9.0f);
                        h[j * side + i] = l.x > -1.5f && l.x < 6.5f && std::fabs(l.z) < 2.0f ? std::numeric_limits<float>::quiet_NaN() : up;
                    }
                }
                t.set({cx, cz}, h);
            }
        }
        // A passage in, 4 m wide and 2.6 high, to a room 12 x 12; its floor where the ground was.
        Built b;
        b.box({-3.0f, -0.5f, -3.0f}, {12.0f, 0.0f, 3.0f});
        b.box({12.0f, -0.5f, -6.0f}, {24.0f, 0.0f, 6.0f});
        if (make == 3) b.box({-90.0f, -0.5f, -90.0f}, {90.0f, 0.0f, 90.0f});
        b.box({make == 2 ? 8.5f : 5.0f, 2.6f, -3.0f}, {12.0f, 2.9f, 3.0f});
        b.box({12.0f, 2.6f, -6.0f}, {24.0f, 2.9f, 6.0f});
        b.place({mouth.x, 0.0, mouth.z}, yaw);
        if (make == 1) {
            const auto shell = std::make_shared<Mesh>();
            shell->sheet = true;
            for (const u32 faces : {4u, 8u}) { // (floors, then ceilings)
                shell->box({faces == 4u ? -3.0f : 5.0f, 0.0f, -3.0f}, {12.0f, 2.6f, 3.0f}, faces | 48u * (faces / 8u));
                shell->box({12.0f, 0.0f, -side_z}, {deep, 2.6f, side_z}, faces | 50u * (faces / 8u));
            }
            b.o = placed(shell, {mouth.x, 0.0, mouth.z}, yaw);
        }
        NavMap map;
        build(map, t, n % 2 != 0 && make != 1 ? b.pieces() : std::vector<Obstacle>{b.o});
        const auto go = [&](const Vec3& from, const Vec3& to, double least) {
            PathSearch s(map, at(b.o, from), at(b.o, to));
            ++ways;
            if (run(s) != SearchState::found) {
                if (lost++ < 6) std::printf("  cave %d (yaw %.0f): %s\n", n, static_cast<double>(yaw), s.reason());
                return;
            }
            double longest = 0.0;
            for (usize k = 1; k < s.path().size(); ++k) longest += std::hypot(s.path()[k].x - s.path()[k - 1].x, s.path()[k].z - s.path()[k - 1].z);
            if (std::fabs(s.path().back().y - static_cast<double>(to.y)) > 0.4 || longest < least) {
                if (badly++ < 6) std::printf("  cave %d: %.1f m from %.1f %.1f %.1f, ends at %.2f, not %.2f\n", n, longest, static_cast<double>(from.x), static_cast<double>(from.y), static_cast<double>(from.z), s.path().back().y, static_cast<double>(to.y));
            }
        };
        const auto room = [&] { return Vec3{static_cast<float>(any(14.0, static_cast<double>(deep) - 2.0)), 0.0f, static_cast<float>(any(2.0 - static_cast<double>(side_z), static_cast<double>(side_z) - 2.0))}; };
        const Vec3 in = room();
        go({-8.0f, 0.0f, 3.0f}, room(), 20.0);
        go(room(), {-8.0f, 0.0f, 0.0f}, 20.0);
        go({in.x, std::min(0.6f * std::min(in.x, half - std::fabs(in.z)), 9.0f), in.z}, in, 24.0); // from right over it: out over the hill and in
        go(in, {in.x, std::min(0.6f * std::min(in.x, half - std::fabs(in.z)), 9.0f), in.z}, 24.0);
        go(room(), room(), 0.0);
    }
    std::printf("  %d of %d ways lost, %d elsewhere\n", lost, ways, badly);
    GIANT_CHECK(lost == 0 && badly == 0);
}

GIANT_TEST("nav floors: a wide cellar is walked down to, the floor of the house over it on the ground or raised on a plinth") {
    std::mt19937 rng(12);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    int lost = 0;
    for (int n = 0; n < 24; ++n) {
        const float half = n % 4 == 0 ? 4.5f : n % 4 == 1 ? 6.0f : n % 4 == 2 ? 8.5f : 12.0f, up = n % 8 < 4 ? 0.1f : 0.5f;
        const DVec3 mid{any(14.0, 50.0), 0.0, any(14.0, 50.0)};
        // The stairs down along x at one side, through a hole in the terrain and in the floor over it.
        const float x0 = -half + 0.6f, x1 = x0 + 4.5f, z0 = -half + 0.4f, z1 = z0 + 1.6f;
        world::Terrain t;
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) {
                const usize side = t.samples();
                world::Terrain::Heights h(side * side, 0.0f);
                for (usize k = 0; k < h.size(); ++k) {
                    const double x = world::k_cell_size * (cx + static_cast<double>(k % side) / static_cast<double>(side)) - mid.x, z = world::k_cell_size * (cz + static_cast<double>(k / side) / static_cast<double>(side)) - mid.z;
                    if (x > static_cast<double>(x0) - 1.0 && x < static_cast<double>(x1) + 1.0 && z > static_cast<double>(z0) - 1.0 && z < static_cast<double>(z1) + 1.0) h[k] = std::numeric_limits<float>::quiet_NaN();
                }
                t.set({cx, cz}, h);
            }
        }
        Built b;
        b.box({-half, -2.9f, -half}, {half, -2.7f, half});
        b.box({-half, up - 0.2f, z1}, {half, up, half});
        b.box({-half, up - 0.2f, -half}, {half, up, z0});
        b.box({-half, up - 0.2f, z0}, {x0, up, z1});
        b.box({x1, up - 0.2f, z0}, {half, up, z1});
        const int steps = static_cast<int>(std::lround((up + 2.7f) / 0.18f));
        for (int k = 1; k < steps; ++k) b.box({x1 - 4.5f * static_cast<float>(k) / static_cast<float>(steps), -2.7f, z0}, {x1 - 4.5f * static_cast<float>(k - 1) / static_cast<float>(steps), up - (up + 2.7f) * static_cast<float>(k) / static_cast<float>(steps), z1});
        b.place(mid, 0.0f);
        NavMap map;
        build(map, t, n % 2 != 0 ? b.pieces() : std::vector<Obstacle>{b.o});
        for (int w = 0; w < 4; ++w) {
            const DVec3 from = at(b.o, {static_cast<float>(any(-3.0, 3.0)), up, 2.0f}), to = at(b.o, {static_cast<float>(any(-3.0, 3.0)), -2.7f, static_cast<float>(any(0.0, static_cast<double>(half) - 1.0))});
            PathSearch s(map, from, to);
            if (run(s) == SearchState::found && std::fabs(s.path().back().y - to.y) < 0.4) continue;
            if (lost++ < 6) std::printf("  cellar %d of %.0f m, its ceiling up to %.1f: %s\n", n, 2.0 * static_cast<double>(half), static_cast<double>(up), s.path().empty() ? s.reason() : "ends over it");
        }
    }
    std::printf("  %d of 96 ways lost\n", lost);
    GIANT_CHECK(lost == 0);
}

GIANT_TEST("nav floors: a plane buried under a hill is no storey: one sent to its height goes to the ground over it, and at once") {
    std::mt19937 rng(9);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    int wrong = 0;
    u32 most = 0;
    for (int n = 0; n < 8; ++n) {
        // A hill falling to under the plane on one side: there the plane is the ground.
        const double slope = any(0.1, 0.5);
        const auto hill = [slope](double x) { return std::clamp(slope * (x - 20.0), -3.0, 9.0); };
        world::Terrain t;
        for (int cz = -2; cz <= 2; ++cz) {
            for (int cx = -2; cx <= 2; ++cx) {
                const usize side = t.samples();
                world::Terrain::Heights h(side * side);
                for (usize k = 0; k < h.size(); ++k) h[k] = static_cast<float>(hill(world::k_cell_size * (cx + static_cast<double>(k % side) / static_cast<double>(side))));
                t.set({cx, cz}, h);
            }
        }
        Built b;
        b.box({-90.0f, -0.5f, -90.0f}, {90.0f, 0.0f, 90.0f});
        if (n % 4 < 2) b.box({8.0f, 12.0f, -30.0f}, {58.0f, 12.3f, 30.0f}); // (a wide roof over it: no ceiling of a cave)
        b.place({32.0, 0.0, 32.0}, 0.0f);
        NavMap map;
        build(map, t, n % 2 != 0 ? b.pieces() : std::vector<Obstacle>{b.o});
        for (int w = 0; w < 6; ++w) {
            // (From the hill, or from the plane where it shows.)
            const double x = w % 2 != 0 ? any(4.0, 12.0) : any(44.0, 58.0), z = any(10.0, 50.0), to = any(46.0, 60.0), to_z = any(10.0, 50.0);
            PathSearch s(map, {x, std::max(hill(x), 0.0), z}, {to, 0.0, to_z});
            const bool found = run(s) == SearchState::found;
            most = std::max(most, s.nodes());
            if (found && std::fabs(s.path().back().y - hill(to)) < 0.6 && std::fabs(s.path().back().x - to) < 1.0) continue;
            if (wrong++ < 6) std::printf("  hill %d way %d: %s\n", n, w, found ? "ends elsewhere" : s.reason());
        }
    }
    std::printf("  %d of 48 wrong; %u samples looked at, at most\n", wrong, most);
    GIANT_CHECK(wrong == 0 && most < 30000);
}

GIANT_TEST("nav floors: a tower higher than the map keeps floors for is walked as far up as it does") {
    Built b = tower(40);
    b.place({32.0, 0.0, 32.0}, 20.0f);
    NavMap map;
    const auto begun = std::chrono::steady_clock::now();
    build(map, level(0.0f), std::vector<Obstacle>{b.o});
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
    usize floors = 0;
    for (const auto& [c, tile] : map.tiles()) floors = std::max(floors, tile.floors.size());
    GIANT_CHECK(floors > 20 && floors <= static_cast<usize>(k_max_floors));
    int reached = 0;
    for (int storey = 1; storey < 40; ++storey) {
        PathSearch s(map, at(b.o, {-3.0f, 0.0f, -8.0f}), at(b.o, {0.0f, floor_at(storey), 0.0f}));
        if (run(s) == SearchState::found && std::fabs(s.path().back().y - static_cast<double>(floor_at(storey))) < 0.3) {
            GIANT_CHECK(reached == storey - 1); // (one after the other, none left out)
            reached = storey;
        }
    }
    std::printf("  %zu floors, %d storeys reached of 40, made in %.0f ms\n", floors, reached, took * 1e3);
    GIANT_CHECK(reached >= 25);
}

GIANT_TEST("nav floors: stairs of high steps and doorsteps are walked up as those of low ones, open at their sides, at any angle") {
    std::mt19937 rng(12);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    const float map_step = NavSettings{}.step_height;
    for (const float rise : {0.2f, 0.28f, 0.3f, 0.35f}) {
        int lost = 0, ways = 0, along = 0, along_lost = 0;
        for (int n = 0; n < 40; ++n) {
            // A flight 2 m wide, its treads 0.4 m or 0.6, up to a deck of its own.
            Built b;
            const float tread = n % 2 != 0 ? 0.6f : 0.4f;
            const int steps = static_cast<int>(std::lround(3.0f / rise));
            for (int k = 0; k < steps; ++k) b.box({tread * static_cast<float>(k), 0.0f, -1.0f}, {tread * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 1.0f});
            const float end = tread * static_cast<float>(steps), top = rise * static_cast<float>(steps);
            b.box({end, top - 0.3f, -3.0f}, {end + 6.0f, top, 3.0f});
            const double x = any(20.0, 44.0), z = any(20.0, 44.0), turned = any(0.0, 360.0); // (one by one: the order of arguments is the compiler's)
            const bool on_grid = n % 5 == 0;
            b.place({x, 0.0, z}, on_grid ? static_cast<float>(90 * (n / 5)) : static_cast<float>(turned));
            // (Right along the map's samples two such treads lie between one and the next, more than a step.)
            const bool two_apart = on_grid && n % 2 == 0 && 2.0f * rise > map_step;
            NavMap map;
            build(map, t, n % 4 >= 2 ? b.pieces() : std::vector<Obstacle>{b.o});
            for (const bool up : {true, false}) {
                const DVec3 low = at(b.o, {-4.0f, 0.0f, 0.5f}), high = at(b.o, {end + 3.0f, top, -0.5f});
                PathSearch s(map, up ? low : high, up ? high : low);
                const bool missed = run(s) != SearchState::found || std::fabs(s.path().back().y - (up ? high.y : low.y)) > 0.3;
                ++(two_apart ? along : ways);
                (two_apart ? along_lost : lost) += missed ? 1 : 0;
            }
        }
        std::printf("  steps of %.2f m: %d of %d ways lost; right along the samples %d of %d\n", static_cast<double>(rise), lost, ways, along_lost, along);
        GIANT_CHECK(lost == 0 && along_lost == 0);
    }
}

GIANT_TEST("nav floors: a loft got to by a ladder alone is kept for the ladder, walked to over it and left by it") {
    const world::Terrain t = level(0.0f);
    Built b;
    b.box({-3.0f, 2.7f, -3.0f}, {3.0f, 3.0f, 3.0f}); // 3 m up in the air, in the middle of a tile
    b.place({32.0, 0.0, 32.0}, 0.0f);
    const std::vector<Obstacle> all{b.o};
    const DVec3 foot = at(b.o, {-4.0f, 0.0f, 0.2f}), head = at(b.o, {-2.4f, 3.0f, 0.2f}), up = at(b.o, {1.5f, 3.0f, 1.0f}), under = at(b.o, {1.5f, 0.0f, 1.0f});
    NavMap map;
    build(map, t, all);
    GIANT_CHECK(map.find({0, 0})->floors.empty()); // (nobody gets there)
    const std::vector<DVec3> ends{foot, head};
    map.set_tile(build_tile({0, 0}, t, all, map.settings(), {}, ends));
    GIANT_CHECK(map.find({0, 0})->floors.size() == 1 && map.find({0, 0})->floors[0].walkable_count > 60);
    for (const DVec3& d : {up, head}) { // (no ladder yet: as near as the ground under it)
        PathSearch s(map, foot, d);
        GIANT_CHECK(run(s) != SearchState::found || s.path().back().y < 0.5);
    }
    map.set_links(std::vector<Link>{{foot, head, true, 0.0f, 7}});
    for (const bool to_loft : {true, false}) {
        PathSearch s(map, to_loft ? under : up, to_loft ? up : under);
        GIANT_CHECK(run(s) == SearchState::found && std::count(s.path_links().begin(), s.path_links().end(), 7u) == 1);
        GIANT_CHECK(std::fabs(s.path().back().y - (to_loft ? 3.0 : 0.0)) < 0.2);
    }
}

GIANT_TEST("nav floors: a way over an upper floor watches the tile it is of") {
    Built b = tower(3);
    b.place({32.0, 0.0, 32.0}, 20.0f);
    NavMap map;
    build(map, level(0.0f), std::vector<Obstacle>{b.o});
    PathSearch s(map, at(b.o, {-3.0f, floor_at(2), 0.0f}), at(b.o, {4.0f, floor_at(2), 0.0f}));
    s.advance(8);
    GIANT_CHECK(s.state() == SearchState::searching && s.tiles_read().size() == 1 && s.tiles_read().count({0, 0}) == 1);
    // Its house gone meanwhile: nothing to walk on there any more.
    map.set_tile(build_tile({0, 0}, level(0.0f), {}, map.settings()));
    GIANT_CHECK(run(s) != SearchState::found || s.path().back().y < 1.0);
}

GIANT_TEST("nav floors: a slab sunk in a lake is swum over, a cellar under the sea's level is walked down to") {
    // A shore falling 0.35 m a metre along x from +6, the lake's level at 0; a slab level with the bank under water.
    world::Terrain t;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
            world::Terrain::Heights h(usize{t.samples()} * t.samples());
            for (usize k = 0; k < h.size(); ++k) h[k] = static_cast<float>(6.0 - 0.35 * (world::k_cell_size * cx + static_cast<double>(k % t.samples()) * t.spacing()));
            t.set({cx, cz}, h);
        }
    }
    world::Water lake;
    lake.kind = world::WaterKind::sea;
    lake.level = 0.0f;
    const std::vector<world::Water> waters{lake};
    Built slab;
    slab.box({-6.0f, -0.4f, -6.0f}, {14.0f, 0.0f, 6.0f});
    slab.place({30.0, -2.5, 32.0}, 0.0f); // (the bed reaches its top at x 24)
    NavMap map;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) map.set_tile(build_tile({cx, cz}, t, std::vector<Obstacle>{slab.o}, map.settings(), waters));
    }
    GIANT_CHECK(map.find({0, 0})->floors.empty());
    for (const bool back : {false, true}) {
        const DVec3 west{4.0, 4.6, 32.0}, east{46.0, 0.0, 32.0};
        PathSearch s(map, back ? east : west, back ? west : east);
        GIANT_CHECK(run(s) == SearchState::found && s.length() < 45.0);
    }
    // A bridge over it, high or low, makes no room of all of it: one swims over the rest from any side.
    for (const float over : {0.8f, 1.7f, 3.1f}) {
        Built bridge;
        bridge.box({-1.5f, 0.0f, -30.0f}, {1.5f, 0.4f, 30.0f});
        bridge.place({33.0, static_cast<double>(over), 32.0}, 0.0f);
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) map.set_tile(build_tile({cx, cz}, t, std::vector<Obstacle>{slab.o, bridge.o}, map.settings(), waters));
        }
        for (const bool back : {false, true}) {
            const DVec3 west{39.0, 0.0, 32.0}, east{54.0, 0.0, 32.0};
            PathSearch s(map, back ? east : west, back ? west : east);
            const SearchState end = run(s);
            if (end != SearchState::found || s.length() >= 18.0) std::printf("  a bridge %.1f m over the water%s: %s %s, %.1f m\n", static_cast<double>(over), back ? ", back" : "", to_string(end), s.reason(), s.length());
            GIANT_CHECK(end == SearchState::found && s.length() < 18.0);
        }
    }
    // A pool sunk in a hall's floor, the hall's ceiling 3.5 m over it: gone round, not along its bottom.
    world::Water pool;
    pool.kind = world::WaterKind::lake;
    pool.level = 0.3f;
    pool.outline = {{26.0, 24.0}, {38.0, 24.0}, {38.0, 40.0}, {26.0, 40.0}};
    Built hall;
    hall.box({-16.0f, -3.0f, -12.0f}, {-6.0f, 0.5f, 12.0f});
    hall.box({6.0f, -3.0f, -12.0f}, {16.0f, 0.5f, 12.0f});
    hall.box({-6.0f, -3.0f, -12.0f}, {6.0f, 0.5f, -8.0f});
    hall.box({-6.0f, -3.0f, 8.0f}, {6.0f, 0.5f, 12.0f});
    hall.box({-6.0f, -3.0f, -8.0f}, {6.0f, -1.7f, 8.0f});
    for (int k = 0; k < 7; ++k) { // steps into it at both ends
        const float in = 0.6f * static_cast<float>(k), top = 0.5f - 0.27f * static_cast<float>(k + 1);
        hall.box({-6.0f + in, -3.0f, -8.0f}, {-5.4f + in, top, 8.0f});
        hall.box({5.4f - in, -3.0f, -8.0f}, {6.0f - in, top, 8.0f});
    }
    hall.box({-16.0f, 4.0f, -12.0f}, {16.0f, 4.3f, 12.0f});
    hall.place({32.0, 0.0, 32.0}, 0.0f);
    for (const bool pieces : {false, true}) {
        NavMap in;
        in.set_tile(build_tile({0, 0}, level(-3.0f), pieces ? hall.pieces() : std::vector<Obstacle>{hall.o}, in.settings(), std::vector<world::Water>{pool}));
        PathSearch s(in, {18.0, 0.5, 32.0}, {46.0, 0.5, 32.0});
        GIANT_CHECK(run(s) == SearchState::found);
        GIANT_CHECK(std::all_of(s.path().begin(), s.path().end(), [](const DVec3& p) { return p.y > 0.2; }) && s.length() > 30.0);
    }
    // Two storeys on a flat 0.5 m over the sea's level, and a cellar under them down to 2.5 m under it.
    const world::Terrain low = level(-3.0f);
    int reached = 0;
    for (int n = 0; n < 24; ++n) {
        lake.level = n < 12 ? -0.5f : 0.0f; // (the cellar's ceiling just over the water, or in it)
        Built b;
        b.box({-6.0f, -3.0f, -5.0f}, {6.0f, -2.5f, 5.0f});
        for (const float side : {-1.0f, 1.0f}) {
            b.box({std::min(5.8f * side, 6.0f * side), -2.5f, -5.0f}, {std::max(5.8f * side, 6.0f * side), 0.25f, 5.0f});
            b.box({-6.0f, -2.5f, std::min(4.8f * side, 5.0f * side)}, {6.0f, 0.25f, std::max(4.8f * side, 5.0f * side)});
        }
        // The floor over it, open over the stairs; and a wide deck round it at its height, where one comes from.
        b.box({-6.0f, 0.2f, -5.0f}, {6.0f, 0.5f, 2.6f});
        b.box({3.0f, 0.2f, 2.6f}, {6.0f, 0.5f, 5.0f});
        b.box({-26.0f, 0.2f, -5.0f}, {-6.0f, 0.5f, 5.0f});
        for (int k = 0; k < 15; ++k) b.box({-1.5f + 0.3f * static_cast<float>(k), -2.5f, 2.6f}, {-1.2f + 0.3f * static_cast<float>(k), -2.3f + 0.2f * static_cast<float>(k), 4.6f});
        for (int k = 0; k < 20; ++k) b.box({-26.3f - 0.3f * static_cast<float>(k), -3.0f, -1.0f}, {-26.0f - 0.3f * static_cast<float>(k), 0.5f - 0.18f * static_cast<float>(k), 1.0f});
        b.place({32.0, 0.0, 32.0}, static_cast<float>(30 * n));
        NavMap house;
        const std::vector<world::Water> sea{lake};
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) house.set_tile(build_tile({cx, cz}, low, n % 2 != 0 ? b.pieces() : std::vector<Obstacle>{b.o}, house.settings(), sea));
        }
        PathSearch s(house, at(b.o, {-12.0f, 0.5f, 0.0f}), at(b.o, {-3.0f, -2.5f, 0.0f}));
        reached += run(s) == SearchState::found && std::fabs(s.path().back().y + 2.5) < 0.3 ? 1 : 0;
    }
    std::printf("  %d of 24 cellars walked down to\n", reached);
    GIANT_CHECK(reached == 24);
}

GIANT_TEST("nav floors: a long way through a town of four storeys is not too far for its floors") {
    const world::Terrain t = level(0.0f);
    NavMap map;
    // (One house's tile, every one of 20 x 2 the same.)
    Built b = tower(4);
    for (int cx = -1; cx <= 20; ++cx) {
        for (int cz = -1; cz <= 2; ++cz) {
            if (cx < 0 || cx == 20 || cz < 0 || cz == 2) { // (the world's edge)
                map.set_tile(build_tile({cx, cz}, {}, {}, map.settings()));
                continue;
            }
            b.place({64.0 * cx + 32.0, 0.0, 64.0 * cz + 32.0}, 30.0f);
            world::Terrain here;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) here.set({cx + dx, cz + dz}, world::Terrain::Heights(usize{here.samples()} * here.samples(), 0.0f));
            }
            map.set_tile(build_tile({cx, cz}, here, std::vector<Obstacle>{b.o}, map.settings()));
        }
    }
    SearchLimits limits;
    limits.max_long_tiles = 88; // (its 40 tiles and those round it, not the 120 floors)
    PathSearch s(map, {4.0, 0.0, 4.0}, {64.0 * 19 + 32.0, static_cast<double>(floor_at(3)), 32.0}, limits);
    GIANT_CHECK(run(s) == SearchState::found && s.length() > 1200.0);
    // (All it read are tiles; the floors have no version of their own to watch.)
    for (const auto& [c, version] : s.tiles_read()) GIANT_CHECK(c.x >= -1 && c.x <= 20 && map.find(c) != nullptr);
}

GIANT_TEST("nav floors: a doorstep on sloping ground is stepped over, up into the door or beside it") {
    for (const float degrees : {0.0f, 12.0f, 20.0f}) {
        int lost = 0;
        for (int n = 0; n < 16; ++n) {
            // The ground falls away from the door, or along the front.
            const bool along = n % 2 != 0;
            const float yaw = 360.0f * static_cast<float>(n) / 16.0f + 3.0f, slope = std::tan(degrees_to_radians(degrees));
            const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(yaw));
            const Vec3 down = rotate(turn, along ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, -1.0f});
            world::Terrain t;
            for (int cz = -1; cz <= 1; ++cz) {
                for (int cx = -1; cx <= 1; ++cx) {
                    world::Terrain::Heights h(usize{t.samples()} * t.samples());
                    for (usize k = 0; k < h.size(); ++k) {
                        const double x = world::k_cell_size * cx + static_cast<double>(k % t.samples()) * t.spacing() - 32.0, z = world::k_cell_size * cz + static_cast<double>(k / t.samples()) * t.spacing() - 32.0;
                        const float off = static_cast<float>(x * static_cast<double>(down.x) + z * static_cast<double>(down.z));
                        h[k] = -slope * (along ? off : std::max(off, 0.0f)); // (level in under the hut)
                    }
                    t.set({cx, cz}, h);
                }
            }
            // A hut 6 x 6 m behind it, its floor 0.3 m over the ground at the door.
            Built b;
            const float floor = 0.3f;
            b.box({-3.2f, floor - 4.0f, 0.0f}, {3.2f, floor, 6.2f});
            b.wall({-3.2f, floor, 0.0f}, {3.2f, floor + 3.0f, 0.2f}, true, 0.0f, 1.6f);
            b.box({-3.2f, floor - 4.0f, 6.0f}, {3.2f, floor + 3.0f, 6.2f});
            b.box({-3.2f, floor - 4.0f, 0.0f}, {-3.0f, floor + 3.0f, 6.2f});
            b.box({3.0f, floor - 4.0f, 0.0f}, {3.2f, floor + 3.0f, 6.2f});
            b.place({32.0, 0.0, 32.0}, yaw);
            NavMap map;
            build(map, t, n % 4 >= 2 ? b.pieces() : std::vector<Obstacle>{b.o});
            PathSearch s(map, at(b.o, {0.0f, along ? 0.0f : -5.0f * slope, -5.0f}), at(b.o, {0.0f, floor, 3.0f}));
            if (run(s) != SearchState::found || std::fabs(s.path().back().y - static_cast<double>(floor)) > 0.3) ++lost;
        }
        std::printf("  ground of %.0f degrees: %d of 16 doorsteps not stepped over\n", static_cast<double>(degrees), lost);
        GIANT_CHECK(lost == 0);
    }
}

GIANT_TEST("nav floors: a flight whose strip between wall and drop misses the samples just where it leaves the ground's floor is climbed") {
    // (Of 800 houses within 6 degrees of cornerwise to the samples 6 were lost: these, and three from the walking towers.)
    struct Spot { double x, z; float yaw; };
    constexpr Spot k_spots[] = {{38.657, 41.828, 39.57f}, {43.769, 18.619, 313.99f}, {46.717, 52.158, 311.58f}, {33.584, 25.516, 310.98f}, {35.670, 12.093, 311.92f}, {35.574, 13.327, 138.94f},
                                {50.8416, 74.1206, 317.861f}, {56.3084, 57.5498, 140.043f}, {64.3441, 76.8254, 224.920f}};
    const world::Terrain t = level(0.0f);
    int lost = 0, ways = 0;
    for (const Spot& spot : k_spots) {
        for (int n = 0; n < 6; ++n) { // (a few millimetres off as well; every other one with two storeys over it)
            const int storeys = 2 + n % 2;
            Built b = tower(storeys);
            b.place({spot.x + 0.003 * (n / 2), 0.0, spot.z - 0.002 * (n / 2)}, spot.yaw);
            NavMap map;
            build(map, t, std::vector<Obstacle>{b.o});
            for (int k = 0; k + 1 < storeys; ++k) {
                for (int way = 0; way < 2; ++way) {
                    const DVec3 from = at(b.o, {-2.0f, floor_at(k + way), 0.0f}), to = at(b.o, {-2.0f, floor_at(k + 1 - way), 0.0f});
                    PathSearch s(map, from, to);
                    ++ways;
                    if (run(s) == SearchState::found && std::fabs(s.path().back().y - to.y) < 0.3 && std::fabs(s.path().front().y - from.y) < 0.3) continue;
                    ++lost;
                    std::printf("  at %.3f %.3f, yaw %.2f, %d storeys, from %d\n", b.o.origin.x, b.o.origin.z, static_cast<double>(spot.yaw), storeys, k + way);
                }
            }
        }
    }
    std::printf("  %d of %d ways lost\n", lost, ways); // (80 before)
    GIANT_CHECK(lost == 0);
}

namespace {
// The most `path` goes up or down at once, looked at every 2 cm on whatever is on top there within 0.9 m of where one is.
double highest_step(const std::vector<DVec3>& path, const Built& b) {
    const Quat back = conjugate(b.o.rotation);
    double most = 0.0, on = 0.0;
    for (usize k = 0; k + 1 < path.size(); ++k) {
        const DVec3 way = path[k + 1] - path[k];
        const int parts = std::max(1, static_cast<int>(std::ceil(std::hypot(way.x, way.z) / 0.02)));
        for (int p = k == 0 ? 0 : 1; p <= parts; ++p) {
            const DVec3 d = path[k] + way * (static_cast<double>(p) / parts) - b.o.origin;
            const Vec3 l = rotate(back, Vec3{static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
            double here = 0.0;
            for (const Box& x : b.boxes) {
                const double top = static_cast<double>(x.hi.y);
                if (l.x >= x.lo.x && l.x <= x.hi.x && l.z >= x.lo.z && l.z <= x.hi.z && (k + static_cast<usize>(p) == 0 ? top < path[0].y + 0.2 : top <= on + 0.9)) here = std::max(here, top);
            }
            if (k != 0 || p != 0) most = std::max(most, std::fabs(here - on));
            on = here;
        }
    }
    return most;
}
// A flight 1.2 m wide of `steps` treads up along x from 0, solid under them, to a deck.
Built flight_of(int steps, float rise, float tread) {
    Built b;
    for (int k = 0; k < steps; ++k) b.box({tread * static_cast<float>(k), 0.0f, -0.6f}, {tread * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 0.6f});
    const float end = tread * static_cast<float>(steps), top = rise * static_cast<float>(steps);
    b.box({end, top - 0.3f, -2.0f}, {end + 3.0f, top, 2.0f});
    return b;
}
} // namespace

GIANT_TEST("nav floors: stairs of every size are walked up and down, set square to the samples or not, over a tile's edge, of one piece or many") {
    std::mt19937 rng(21);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    int lost = 0, ways = 0, hops = 0, n = 0;
    for (const float rise : {0.16f, 0.18f, 0.2f, 0.22f, 0.25f, 0.28f, 0.3f}) {
        for (const float tread : {0.22f, 0.25f, 0.3f, 0.36f}) {
            for (int k = 0; k < 4; ++k, ++n) {
                Built b = flight_of(static_cast<int>(std::lround(2.8f / rise)), rise, tread);
                const float end = b.boxes.back().lo.x, top = b.boxes.back().hi.y;
                const double x = any(20.0, 44.0), z = any(20.0, 44.0), over_edge = any(-3.0, 0.0), turned = any(0.0, 360.0);
                b.place({k == 1 ? 64.0 + over_edge : k == 2 && n % 8 == 2 ? 63.98 - 0.08 * (n / 8 % 4) : x, 0.0, z}, k == 3 ? static_cast<float>(turned) : k == 1 ? 0.0f : static_cast<float>(90 * (n % 4)));
                NavMap map;
                build(map, t, n % 3 == 0 ? b.pieces() : std::vector<Obstacle>{b.o});
                const DVec3 low = at(b.o, {-3.0f, 0.0f, 0.3f}), high = at(b.o, {end + 2.0f, top, -0.3f});
                for (const bool up : {true, false}) {
                    PathSearch s(map, up ? low : high, up ? high : low);
                    ++ways;
                    if (run(s) != SearchState::found || std::fabs(s.path().back().y - (up ? high.y : low.y)) > 0.3) {
                        ++lost;
                        std::printf("  steps of %.2f m, %.2f deep, %s, at %.2f %.2f: no way %s\n", static_cast<double>(rise), static_cast<double>(tread), k == 3 ? "turned" : k == 1 ? "over the edge" : "square", b.o.origin.x, b.o.origin.z, up ? "up" : "down");
                    } else if (highest_step(s.path(), b) > static_cast<double>(NavSettings{}.step_height) + 0.01) {
                        ++hops;
                    }
                }
            }
        }
    }
    std::printf("  %d of %d ways lost, %d over a side\n", lost, ways, hops);
    GIANT_CHECK(lost == 0 && hops * 50 <= ways);
}

GIANT_TEST("nav floors: what is no stairs is not climbed: steps too high, planks leant on each other, the side of a flight") {
    std::mt19937 rng(22);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    int climbed = 0, sides = 0, lost = 0;
    constexpr int k_each = 40;
    for (int n = 0; n < k_each * 3; ++n) {
        const int kind = n % 3;
        // (Steps half a metre high and as deep; a heap of planks 0.3 m up every 8 cm; a good flight, asked for from beside it.)
        // (... or a gentle one, two of whose steps are as high as one of a steep flight.)
        Built b = kind == 0 ? flight_of(6, 0.5f, 0.5f) : kind == 1 ? flight_of(10, 0.3f, 0.08f) : n % 2 != 0 ? flight_of(11, 0.25f, 0.25f) : flight_of(20, n % 4 == 0 ? 0.14f : 0.15f, 0.3f);
        const float end = b.boxes.back().lo.x, top = b.boxes.back().hi.y;
        const double x = any(20.0, 44.0), z = any(20.0, 44.0), turned = any(0.0, 360.0);
        b.place({x, 0.0, z}, n % 2 == 0 ? static_cast<float>(90 * (n / 6 % 4)) : static_cast<float>(turned));
        NavMap map;
        build(map, t, n % 4 >= 2 ? b.pieces() : std::vector<Obstacle>{b.o});
        const DVec3 high = at(b.o, {end + 1.5f, top, -0.3f});
        PathSearch s(map, kind == 2 ? at(b.o, {0.5f * end, 0.0f, 1.6f}) : at(b.o, {-3.0f, 0.0f, 0.3f}), high);
        const bool there = run(s) == SearchState::found && std::fabs(s.path().back().y - high.y) < 0.3;
        if (kind != 2) climbed += there ? 1 : 0;
        else if (!there) ++lost;
        else sides += highest_step(s.path(), b) > static_cast<double>(NavSettings{}.step_height) + 0.01 ? 1 : 0;
    }
    std::printf("  %d of %d heaps climbed; of %d flights asked for from beside %d got up over the side, %d not at all\n", climbed, 2 * k_each, k_each, sides, lost);
    // (Cut cornerwise from the ground to the second tread, now and then: 5 of 400. Walkers go round, as at any corner.)
    GIANT_CHECK(climbed == 0 && lost == 0 && sides * 10 <= k_each);
}

GIANT_TEST("nav floors: a low rail along the middle of a flight is not stepped over, in one piece or many, at any angle") {
    std::mt19937 rng(23);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    const world::Terrain t = level(0.0f);
    int over_it = 0, lost = 0, all = 0;
    for (const float rise : {0.15f, 0.25f}) {
        for (const float rail : {0.6f, 0.7f, 0.9f}) {
            for (int n = 0; n < 12; ++n, ++all) {
                // 2.4 m wide, the rail 5 cm; from one side to the other on the same tread: round by the foot or the top.
                Built b;
                const int steps = static_cast<int>(std::lround(2.8f / rise));
                for (int k = 0; k < steps; ++k) {
                    b.box({0.3f * static_cast<float>(k), 0.0f, -1.2f}, {0.3f * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 1.2f});
                    b.box({0.3f * static_cast<float>(k), 0.0f, -0.025f}, {0.3f * static_cast<float>(k + 1), rise * static_cast<float>(k + 1) + rail, 0.025f});
                }
                const float end = 0.3f * static_cast<float>(steps), top = rise * static_cast<float>(steps);
                b.box({end, top - 0.3f, -2.0f}, {end + 3.0f, top, 2.0f});
                const double x = any(20.0, 44.0), z = any(20.0, 44.0), turned = any(0.0, 360.0);
                b.place({x, 0.0, z}, n % 4 == 0 ? static_cast<float>(90 * (n / 4)) : static_cast<float>(turned));
                NavMap map;
                build(map, t, n % 2 != 0 ? b.pieces() : std::vector<Obstacle>{b.o});
                const float on = 0.3f * static_cast<float>(steps / 2) + 0.15f, y = rise * static_cast<float>(steps / 2 + 1);
                PathSearch s(map, at(b.o, {on, y, -0.6f}), at(b.o, {on, y, 0.6f}));
                if (run(s) != SearchState::found) ++lost;
                else over_it += highest_step(s.path(), b) > static_cast<double>(rail) - 0.05 ? 1 : 0;
            }
        }
    }
    std::printf("  %d of %d over the rail, %d lost\n", over_it, all, lost);
    GIANT_CHECK(over_it == 0 && lost == 0);
}

GIANT_TEST("nav floors: a flight of low steps with one higher, its first, one on the way or its last, is walked up and down") {
    std::mt19937 rng(31);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    world::Terrain t;
    for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) t.set({cx, cz}, world::Terrain::Heights(usize{t.samples()} * t.samples(), 0.0f));
    }
    int lost = 0, all = 0;
    for (const int odd : {0, 4, 15}) {
        for (const float high : {0.22f, 0.27f, 0.3f}) {
            for (int n = 0; n < 12; ++n) {
                Built b;
                float y = 0.0f;
                for (int k = 0; k < 16; ++k) {
                    y += k == odd ? high : 0.17f;
                    b.box({0.3f * static_cast<float>(k), 0.0f, -0.8f}, {0.3f * static_cast<float>(k + 1), y, 0.8f});
                }
                b.box({4.8f, y - 0.3f, -2.0f}, {7.8f, y, 2.0f});
                const double x = any(28.0, 36.0), turned = any(0.0, 360.0);
                b.place({x, 0.0, 32.0}, n % 2 == 0 ? static_cast<float>(90 * (n / 2)) : static_cast<float>(turned));
                NavMap map;
                build(map, t, n % 3 == 0 ? b.pieces() : std::vector<Obstacle>{b.o});
                const DVec3 foot = at(b.o, {-2.0f, 0.0f, 0.0f}), top = at(b.o, {6.3f, y, 0.0f});
                for (const bool up : {true, false}) {
                    ++all;
                    const DVec3& end = up ? top : foot;
                    PathSearch s(map, up ? foot : top, end);
                    if (run(s) == SearchState::found && std::fabs(s.path().back().y - end.y) < 0.3) continue;
                    ++lost;
                    std::printf("  step %d of %.2f m, n %d, %s: no way\n", odd + 1, static_cast<double>(high), n, up ? "up" : "down");
                }
            }
        }
    }
    std::printf("  %d of %d ways lost\n", lost, all);
    GIANT_CHECK(lost == 0);
}

GIANT_TEST("nav floors: a flight of high steps is walked up from ground that slopes along or across it") {
    std::mt19937 rng(24);
    const auto any = [&](double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rng()) / 4294967296.0; };
    int lost = 0, all = 0;
    for (const double slope : {0.15, 0.3}) {
        // The ground up along +z.
        world::Terrain t;
        for (int cz = -1; cz <= 1; ++cz) {
            for (int cx = -1; cx <= 1; ++cx) {
                world::Terrain::Heights h(usize{t.samples()} * t.samples());
                for (usize k = 0; k < h.size(); ++k) h[k] = static_cast<float>(slope * (world::k_cell_size * cz + static_cast<double>(k / t.samples()) * t.spacing() - 32.0));
                t.set({cx, cz}, h);
            }
        }
        for (const float rise : {0.16f, 0.25f, 0.27f, 0.3f}) {
            for (int n = 0; n < 24; ++n, ++all) {
                // Its treads go on down under the ground: it begins wherever that is.
                Built b;
                const float tread = n % 2 != 0 ? 0.25f : 0.3f;
                const int steps = static_cast<int>(std::lround(3.0f / rise));
                for (int k = -12; k < steps; ++k) b.box({tread * static_cast<float>(k), rise * static_cast<float>(k + 1) - 2.0f, -0.8f}, {tread * static_cast<float>(k + 1), rise * static_cast<float>(k + 1), 0.8f});
                const float end = tread * static_cast<float>(steps), top = rise * static_cast<float>(steps);
                b.box({end, top - 0.3f, -2.0f}, {end + 3.0f, top, 2.0f});
                const double x = any(28.0, 36.0), turned = any(0.0, 360.0);
                b.place({x, 0.0, 32.0}, n % 4 == 0 ? static_cast<float>(90 * (n / 4)) : static_cast<float>(turned));
                NavMap map;
                build(map, t, n % 3 == 0 ? b.pieces() : std::vector<Obstacle>{b.o});
                DVec3 foot = at(b.o, {-5.0f, 0.0f, 0.2f});
                foot.y = slope * (foot.z - 32.0);
                const DVec3 high = at(b.o, {end + 1.5f, top, 0.0f});
                PathSearch s(map, foot, high);
                if (run(s) == SearchState::found && std::fabs(s.path().back().y - high.y) < 0.3) continue;
                ++lost;
                std::printf("  slope %.2f, steps of %.2f m, %.2f deep, n %d: no way\n", slope, static_cast<double>(rise), static_cast<double>(tread), n);
            }
        }
    }
    std::printf("  %d of %d flights lost\n", lost, all);
    GIANT_CHECK(lost * 50 <= all);
}
