// Buildings snapped together from several kit placements break as one (world::Kit::joins).
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <random>
#include <tuple>
#include <vector>

using namespace giant;
using namespace giant::sim;
using world::Entity;
using world::EntityId;
using world::Scene;

namespace {

world::KitPiece cube(DVec3 at, Vec3 scale, world::Surface surface = world::Surface::concrete) {
    world::KitPiece p;
    p.shape = world::Shape::cube;
    p.transform.position = at;
    p.transform.scale = scale;
    p.material.surface = surface;
    return p;
}

world::Kit kit(std::string name, std::vector<world::KitPiece> pieces) {
    world::Kit k;
    k.name = std::move(name);
    k.breakable = true;
    k.pieces = std::move(pieces);
    return k;
}

// A wall 4 m long and 3 m tall, of eight panels, along x; a floor 4 m square, of four slabs.
world::Kit wall() {
    std::vector<world::KitPiece> p;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) p.push_back(cube({x - 1.5, 0.75 + 1.5 * y, 0.0}, {1.0f, 1.5f, 0.2f}));
    }
    return kit("wall", std::move(p));
}
world::Kit slab() {
    std::vector<world::KitPiece> p;
    for (const double x : {-1.0, 1.0}) {
        for (const double z : {-1.0, 1.0}) p.push_back(cube({x, 0.1, z}, {2.0f, 0.2f, 2.0f}));
    }
    return kit("floor", std::move(p));
}

// The same slab pre-cut: each of its four in two again.
world::Kit cut_slab() {
    world::Kit k = slab();
    for (u32 i = 0; i < 4; ++i) {
        k.pieces[i].level = 1;
        for (const double x : {-0.5, 0.5}) {
            world::KitPiece half = k.pieces[i];
            half.transform.position.x += x;
            half.transform.scale.x = 1.0f;
            half.parent = i;
            half.level = 2;
            k.pieces.push_back(half);
        }
    }
    return k;
}

// A piece 0.2 m thick, solid as what stands on its outline: a wall's (x, y), or a floor's lying (x, z).
using Outline = std::vector<std::array<float, 2>>;
world::KitPiece outlined(const Outline& outline, bool lies, world::Surface surface) {
    world::KitPiece p;
    p.shape = world::Shape::mesh;
    p.mesh = "cut";
    p.material.surface = surface;
    for (const auto& c : outline) {
        for (const float z : {-0.1f, 0.1f}) p.hull.push_back(lies ? Vec3{c[0], 0.1f + z, c[1]} : Vec3{c[0], c[1], z});
    }
    return p;
}

// An outline in twelve as a cutter's are: the biggest halved each time, by a cut through its middle
// any way round. Each one's bounds reach far into its neighbours'. `gap` m between them.
std::vector<Outline> cut_up(const Outline& whole, u32 seed, float gap = 0.0f) {
    std::mt19937 rng(seed);
    std::vector<Outline> pieces{whole};
    const auto area = [](const Outline& o) {
        float sum = 0.0f;
        for (usize i = 0; i < o.size(); ++i) {
            const auto &p = o[i], &q = o[(i + 1) % o.size()];
            sum += 0.5f * (p[0] * q[1] - p[1] * q[0]);
        }
        return sum;
    };
    while (pieces.size() < 12) {
        const auto big = std::max_element(pieces.begin(), pieces.end(), [&](const Outline& p, const Outline& q) { return area(p) < area(q); });
        const Outline was = *big;
        std::array<float, 2> middle{};
        for (const auto& c : was) {
            middle[0] += c[0] / static_cast<float>(was.size());
            middle[1] += c[1] / static_cast<float>(was.size());
        }
        const float turn = static_cast<float>(rng() % 628u) * 0.01f;
        const float nx = std::cos(turn), ny = std::sin(turn);
        const auto side = [&](float sign) { // (what is half the gap past the cut on that side)
            Outline half;
            for (usize i = 0; i < was.size(); ++i) {
                const auto &p = was[i], &q = was[(i + 1) % was.size()];
                const float s = sign * ((p[0] - middle[0]) * nx + (p[1] - middle[1]) * ny) - 0.5f * gap;
                const float t = sign * ((q[0] - middle[0]) * nx + (q[1] - middle[1]) * ny) - 0.5f * gap;
                if (s >= 0.0f) half.push_back(p);
                if ((s < 0.0f) != (t < 0.0f)) half.push_back({p[0] + (q[0] - p[0]) * s / (s - t), p[1] + (q[1] - p[1]) * s / (s - t)});
            }
            return half;
        };
        const Outline past = side(1.0f);
        *big = side(-1.0f);
        pieces.push_back(past);
    }
    return pieces;
}
// wall() of brick so, and slab().
world::Kit cut_wall(u32 seed, float gap = 0.0f) {
    std::vector<world::KitPiece> out;
    for (const Outline& o : cut_up({{-2, 0}, {2, 0}, {2, 3}, {-2, 3}}, seed, gap)) out.push_back(outlined(o, false, world::Surface::brick));
    return kit("wall", std::move(out));
}
world::Kit cut_floor(u32 seed) {
    std::vector<world::KitPiece> out;
    for (const Outline& o : cut_up({{-2, -2}, {2, -2}, {2, 2}, {-2, 2}}, seed)) out.push_back(outlined(o, true, world::Surface::concrete));
    return kit("floor", std::move(out));
}
bool is_foot(const world::KitPiece& p) {
    return std::any_of(p.hull.begin(), p.hull.end(), [](const Vec3& c) { return c.y < 0.1f; });
}

struct Town {
    JobSystem jobs{2};
    PhysicsWorld physics{jobs};
    ScenePhysics follow;
    Scene scene;
    explicit Town(const ScenePhysicsSettings& how = {}, bool joins = true) : follow(physics, how) {
        Entity e;
        e.shape = world::Shape::plane;
        e.transform.scale = {400.0f, 1.0f, 400.0f};
        scene.add(e);
        for (world::Kit k : {wall(), slab()}) {
            k.joins = joins;
            scene.kits.push_back(std::move(k));
        }
    }
    EntityId place(const std::string& name, const DVec3& at, float turned = 0.0f, float scale = 1.0f) {
        Entity e;
        e.shape = world::Shape::kit;
        e.kit = name;
        e.transform.position = at;
        e.transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turned);
        e.transform.scale = {scale, scale, scale};
        return scene.add(e);
    }
    // A tower 8 m square: eight walls and four floors a storey, 3.2 m each. The placements, storey by storey.
    std::vector<EntityId> tower(int storeys, const DVec3& at = {}, float turned = 0.0f) {
        std::vector<EntityId> out;
        const Quat way = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, turned);
        const auto put = [&](const char* name, const Vec3& to, float more) {
            const Vec3 there = rotate(way, to);
            out.push_back(place(name, at + DVec3{there.x, there.y, there.z}, turned + more));
        };
        for (int s = 0; s < storeys; ++s) {
            const float y = 3.2f * static_cast<float>(s);
            for (const float u : {-2.0f, 2.0f}) {
                put("wall", {u, y, 3.9f}, 0.0f);
                put("wall", {u, y, -3.9f}, 0.0f);
                put("wall", {3.9f, y, u}, 0.5f * k_pi);
                put("wall", {-3.9f, y, u}, 0.5f * k_pi);
                for (const float v : {-2.0f, 2.0f}) put("floor", {u, y + 3.0f, v}, 0.0f);
            }
        }
        return out;
    }
    void run(int steps) {
        for (int i = 0; i < steps; ++i) {
            const world::SceneChanges c = scene.take_changes();
            follow.sync(scene, c.ids, c.all);
            physics.step(1.0 / 60.0);
            follow.update_poses();
        }
    }
    void settle(int steps = 1500) {
        for (int i = 0; i < steps && (i < 10 || follow.stats().straining > 0); ++i) run(1);
    }
    usize down(EntityId id) const {
        const auto it = follow.piece_poses().find(id);
        return it == follow.piece_poses().end() ? 0 : it->second.size();
    }
    usize down(const std::vector<EntityId>& ids) const {
        return std::accumulate(ids.begin(), ids.end(), usize{0}, [this](usize n, EntityId id) { return n + down(id); });
    }
    void out(const std::vector<EntityId>& ids, u32 pieces = 8) {
        std::vector<ScenePhysics::Strike> strikes;
        for (const EntityId id : ids) {
            for (u32 p = 0; p < pieces; ++p) strikes.push_back({id, p, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f});
        }
        follow.strike(strikes);
    }
    double top(const DVec3& at) const {
        const auto hit = physics.raycast({at.x, at.y + 100.0, at.z}, {0.0f, -1.0f, 0.0f}, 200.0);
        return hit ? hit->point.y - at.y : 0.0;
    }
};

// Each piece of them in 8, or a floor's in 4: some 3,000 in a tower of five storeys.
void cut_fine(std::vector<world::Kit>& kits) {
    for (world::Kit& k : kits) {
        std::vector<world::KitPiece> fine;
        for (const world::KitPiece& p : k.pieces) {
            const bool flat = p.transform.scale.y < 0.5f;
            for (int a = 0; a < 2; ++a) {
                for (int c = 0; c < (flat ? 2 : 4); ++c) {
                    world::KitPiece q = p;
                    q.transform.scale.x *= 0.5f;
                    float& other = flat ? q.transform.scale.z : q.transform.scale.y;
                    const float was = other;
                    other = was / (flat ? 2.0f : 4.0f);
                    q.transform.position.x += (a - 0.5) * static_cast<double>(q.transform.scale.x);
                    (flat ? q.transform.position.z : q.transform.position.y) += (c + 0.5) * static_cast<double>(other) - 0.5 * static_cast<double>(was);
                    fine.push_back(q);
                }
            }
        }
        k.pieces = std::move(fine);
    }
}

} // namespace

GIANT_TEST("joined: a tower of wall and floor kits stands with a wall out, and comes down with most of its ground floor") {
    for (const float turned : {0.0f, 0.6f}) { // (along the axes, and askew)
        Town one;
        const std::vector<EntityId> a = one.tower(5, {30.0, 0.0, 20.0}, turned);
        one.run(5);
        GIANT_CHECK(one.follow.stats().joined == 0); // (nothing struck: each by itself)
        one.out({a[0]});
        one.settle();
        std::printf("  a wall out: %zu down, %u gave, %u joined\n", one.down(a), one.follow.stats().bonds_gave, one.follow.stats().joined);
        GIANT_CHECK(one.follow.stats().joined == a.size() && one.down(a) >= 8 && one.down(a) <= 12);
        GIANT_CHECK(one.follow.stats().broken_kits >= 1 && one.follow.stats().broken_kits < 4);
        Town six;
        const std::vector<EntityId> b = six.tower(5, {30.0, 0.0, 20.0}, turned);
        six.run(5);
        six.out({b[0], b[1], b[2], b[3], b[8], b[9]}); // (of the first storey: 0 to 3 and 6 to 9 are walls)
        six.settle();
        six.run(300);
        std::printf("  six of eight walls out: %zu of %zu down, %.1f m stands\n", six.down(b), usize{5 * (8 * 8 + 4 * 4)}, six.top({30.0, 0.0, 20.0}));
        GIANT_CHECK(six.down(b) > 300 && six.top({30.0, 0.0, 20.0}) < 9.0);
    }
}

GIANT_TEST("joined: what a storey carries falls with it, unless its kits are not to join") {
    for (const bool joins : {true, false}) {
        Town t({}, joins);
        const std::vector<EntityId> a = t.tower(3);
        t.run(5);
        std::vector<EntityId> ground;
        for (usize i = 0; i < 12; ++i) {
            if (i % 6 < 4) ground.push_back(a[i]);
        }
        t.out(ground);
        t.run(400);
        const std::vector<EntityId> above(a.begin() + 12, a.end());
        std::printf("  %s: %zu above down, %.1f m stands\n", joins ? "joined" : "apart", t.down(above), t.top({0.0, 0.0, 0.0}));
        GIANT_CHECK(joins ? t.down(above) == 160 && t.top({}) < 5.0 : t.down(above) == 0 && t.top({}) > 9.0);
        GIANT_CHECK((t.follow.stats().joined > 0) == joins);
    }
}

GIANT_TEST("joined: from outside each placement's pieces are its own, and stopping makes it whole") {
    Town t;
    const std::vector<EntityId> a = t.tower(2);
    t.run(5);
    const usize bodies = t.physics.size();
    t.out({a[0]});
    t.run(1);
    for (const auto& [id, poses] : t.follow.piece_poses()) {
        const Entity* e = t.scene.find(id);
        if (e == nullptr) continue; // (the building's own)
        const world::Kit* k = t.scene.find_kit(e->kit);
        for (const PiecePose& p : poses) GIANT_CHECK(p.piece < k->pieces.size());
    }
    // A ray on another wall names it and its piece; its redraw does not name what the scene has not.
    const auto hit = t.physics.raycast({2.5, 0.7, -10.0}, {0.0f, 0.0f, 1.0f}, 20.0);
    GIANT_CHECK(hit.has_value());
    const ScenePhysics::Owner on = t.follow.owner_of(hit->body, hit->part);
    const Entity* e = t.scene.find(on.entity);
    GIANT_CHECK(e != nullptr && e->kit == "wall" && e->transform.position.z < 0.0 && on.piece && *on.piece < 4);
    for (const EntityId id : t.follow.take_redraw()) GIANT_CHECK(t.scene.find(id) != nullptr);
    GIANT_CHECK(t.follow.body_of(a[1]) == hit->body && t.follow.breaks(hit->body));
    // Struck through that, the piece named is the one that comes loose.
    const ScenePhysics::Strike s{on.entity, *on.piece, 1.0e6f, {0.0f, 0.0f, 1.0f}, 0.0f};
    GIANT_CHECK(t.follow.strike(std::span<const ScenePhysics::Strike>(&s, 1))[0] >= 1);
    const auto& poses = t.follow.piece_poses().at(on.entity);
    GIANT_CHECK(std::any_of(poses.begin(), poses.end(), [&](const PiecePose& p) { return p.piece == *on.piece; }));
    for (const world::KeptKit& k : t.follow.damage()) GIANT_CHECK(t.scene.find(k.entity) != nullptr && k.pieces.size() == t.down(k.entity));
    t.follow.reset_poses();
    GIANT_CHECK(t.down(a) == 0 && t.follow.stats().joined == 0 && t.follow.stats().broken_kits == 0 && t.physics.size() == bodies);
    for (const EntityId id : a) GIANT_CHECK(t.follow.body_of(id) != k_no_body);
    // And again the same.
    t.out({a[0]});
    t.run(1);
    GIANT_CHECK(t.follow.stats().joined == a.size());
}

GIANT_TEST("joined: rubble saved lying on nothing comes down once something stirs; what lies on something stays") {
    Town t;
    const EntityId hangs = t.place("floor", {0.0, 0.0, 0.0}), lies = t.place("floor", {20.0, 0.0, 0.0}), other = t.place("wall", {60.0, 0.0, 0.0});
    // A shelf: a thin wall 3 m tall, on it a slab lying across by a hand's breadth of its width.
    Entity shelf;
    shelf.shape = world::Shape::cube;
    shelf.transform.position = {30.7, 1.5, 0.0};
    shelf.transform.scale = {0.12f, 3.0f, 4.0f};
    t.scene.add(shelf);
    t.run(5);
    world::CellDamage cell;
    const auto kept_at = [&](EntityId id, std::initializer_list<DVec3> at) {
        world::KeptKit k;
        const Entity& e = *t.scene.find(id);
        k.entity = id;
        k.kit = e.kit;
        k.position = e.transform.position;
        k.rotation = e.transform.rotation;
        k.scale = e.transform.scale;
        u32 i = 0;
        for (const DVec3& p : at) {
            world::KeptPiece piece;
            piece.piece = i++;
            piece.position = p;
            piece.scale = {2.0f, 0.2f, 2.0f};
            k.pieces.push_back(piece);
        }
        cell.kits.push_back(k);
    };
    kept_at(hangs, {{0.0, 6.0, 8.0}, {1.0, 6.15, 8.5}});
    kept_at(lies, {{20.0, 0.1, 8.0}, {30.0, 3.1, 0.0}, {30.2, 3.3, 0.1}});
    world::sort_damage(cell);
    t.scene.set_damage(world::cell_of({0.0, 0.0, 0.0}), cell);
    t.run(200);
    const auto y = [&](EntityId id, u32 piece) {
        for (const PiecePose& p : t.follow.piece_poses().at(id)) {
            if (p.piece == piece) return p.at.position.y;
        }
        return -1.0;
    };
    t.out({other});
    t.run(900);
    std::printf("  hung at %.2f %.2f, lay at %.2f %.2f %.2f\n", y(hangs, 0), y(hangs, 1), y(lies, 0), y(lies, 1), y(lies, 2));
    GIANT_CHECK(y(hangs, 0) < 0.5 && y(hangs, 1) < 0.6);
    GIANT_CHECK(std::fabs(y(lies, 0) - 0.1) < 0.01 && std::fabs(y(lies, 1) - 3.1) < 0.01 && std::fabs(y(lies, 2) - 3.3) < 0.01);
    GIANT_CHECK(t.physics.stats().active == 0);
}

// The wall cut other ways too: into 2, 12 and 24 panels.
void cut_other_ways(world::Kit& k) {
    std::vector<world::Kit> cuts;
    for (const auto& [across, up] : {std::pair{2, 1}, std::pair{4, 3}, std::pair{6, 4}}) {
        std::vector<world::KitPiece> p;
        const Vec3 size{4.0f / static_cast<float>(across), 3.0f / static_cast<float>(up), 0.2f};
        for (int y = 0; y < up; ++y) {
            for (int x = 0; x < across; ++x) p.push_back(cube({(x + 0.5) * 4.0 / across - 2.0, (y + 0.5) * 3.0 / up, 0.0}, size));
        }
        cuts.push_back(kit("", std::move(p)));
    }
    k.other_cuts.set(std::move(cuts));
    world::match_cuts(k);
}

GIANT_TEST("joined: each wall breaks by its own cut of several, saved, loaded and wrecked further by the same") {
    Town t;
    cut_other_ways(t.scene.kits[0]);
    const std::vector<EntityId> a = t.tower(3);
    std::vector<usize> cuts;
    for (const EntityId id : a) {
        const world::Kit* k = t.scene.kit_of(*t.scene.find(id));
        if (k->name != "floor" && std::find(cuts.begin(), cuts.end(), k->pieces.size()) == cuts.end()) cuts.push_back(k->pieces.size());
    }
    GIANT_CHECK(cuts.size() == 4);
    t.run(5);
    // All of its pieces out of one wall after another, by its own cut's count.
    const auto whole_out = [&t](EntityId id) {
        std::vector<ScenePhysics::Strike> strikes;
        const u32 n = static_cast<u32>(t.scene.kit_of(*t.scene.find(id))->pieces.size());
        for (u32 p = 0; p < n + 5; ++p) strikes.push_back({id, p, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f}); // (some it has not)
        t.follow.strike(strikes);
        return n;
    };
    usize out = 0;
    for (const usize i : {usize{0}, usize{2}}) {
        const u32 n = whole_out(a[i]);
        GIANT_CHECK(t.down(a[i]) == n);
        out += n;
    }
    t.run(400);
    GIANT_CHECK(t.down(a) >= out && t.follow.stats().joined == a.size());
    const usize was = t.down(a);
    world::Damage kept;
    for (const world::KeptKit& k : t.follow.damage()) {
        const Entity& e = *t.scene.find(k.entity);
        GIANT_CHECK(k.kit == e.kit && t.scene.cut_as(k) && k.pieces.size() == t.down(k.entity));
        for (const world::KeptPiece& p : k.pieces) GIANT_CHECK(p.piece < t.scene.kit_of(e)->pieces.size());
        kept[world::cell_of(k.position)].kits.push_back(k);
    }
    for (auto& [c, d] : kept) {
        world::sort_damage(d);
        t.scene.set_damage(c, d);
    }
    t.run(5);
    GIANT_CHECK(t.down(a) == was && t.down(a[0]) == t.scene.kit_of(*t.scene.find(a[0]))->pieces.size());
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) whole_out(a[i]);
    }
    t.run(500);
    GIANT_CHECK(t.top({0.0, 0.0, 0.0}) < 5.0);
    t.follow.reset_poses();
    GIANT_CHECK(t.down(a) == was);
}

GIANT_TEST("joined: kept, saved and wrecked further") {
    Town t;
    const std::vector<EntityId> a = t.tower(3);
    t.run(5);
    t.out({a[0], a[2]});
    t.run(400);
    const usize was = t.down(a);
    GIANT_CHECK(was >= 16);
    world::Damage kept;
    for (const world::KeptKit& k : t.follow.damage()) kept[world::cell_of(k.position)].kits.push_back(k);
    for (auto& [c, d] : kept) {
        world::sort_damage(d);
        t.scene.set_damage(c, d);
    }
    t.run(5);
    std::printf("  %zu down, kept %zu, %u joined\n", was, t.down(a), t.follow.stats().joined);
    GIANT_CHECK(t.down(a) == was && t.follow.stats().joined == 0 && t.top({0.0, 0.0, 0.0}) > 9.0);
    for (const EntityId id : a) GIANT_CHECK(t.down(id) == 0 || t.follow.as_kept(id));
    // The rest of the ground floor out: what stands above, carried by nothing now, comes down.
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(a[i]);
    }
    t.out(ground);
    t.run(500);
    std::printf("  the rest: %zu down, %u joined, %.1f m stands\n", t.down(a), t.follow.stats().joined, t.top({0.0, 0.0, 0.0}));
    // (The two walls down already hold nothing: they stay out of it.)
    GIANT_CHECK(t.follow.stats().joined == a.size() - 2 && t.down(a) > 200 && t.top({0.0, 0.0, 0.0}) < 5.0);
    // Stopped: as it was kept.
    t.follow.reset_poses();
    GIANT_CHECK(t.down(a) == was);
}

GIANT_TEST("joined: a placement taken out, or moved, brings nothing down; put back it is one of them again") {
    Town t;
    const std::vector<EntityId> a = t.tower(3);
    t.run(5);
    t.out({a[0]}, 1);
    t.run(60);
    const usize was = t.down(a);
    const Entity gone = *t.scene.find(a[1]);
    t.scene.remove(a[1]);
    t.run(60);
    GIANT_CHECK(t.down(a) == was && t.follow.stats().joined == a.size() - 1);
    GIANT_CHECK(!t.physics.raycast({-2.5, 0.7, -10.0}, {0.0f, 0.0f, 1.0f}, 9.0)); // (its own place is open)
    t.scene.modify(a[4])->transform.position.x += 40.0;
    t.run(60);
    GIANT_CHECK(t.down(a) == was && t.follow.stats().joined == a.size() - 2 && t.follow.body_of(a[4]) != t.follow.body_of(a[5]));
    t.scene.add(gone);
    t.run(5);
    GIANT_CHECK(t.follow.stats().joined == a.size() - 1);
    GIANT_CHECK(t.physics.raycast({-2.5, 0.7, -10.0}, {0.0f, 0.0f, 1.0f}, 9.0).has_value());
    // One with pieces in the air taken out.
    t.out({a[6], a[7]});
    t.run(3);
    t.scene.remove(a[6]);
    t.run(300);
    GIANT_CHECK(t.down(a[6]) == 0);
    // All of them: nothing is left of it.
    for (const EntityId id : a) {
        if (t.scene.find(id) != nullptr) t.scene.remove(id);
    }
    t.run(5);
    const ScenePhysicsStats s = t.follow.stats();
    GIANT_CHECK(s.joined == 0 && s.broken_kits == 0 && s.rubble == 0 && s.flying == 0 && s.loose_pieces == 0 && t.physics.size() == 1);
}

GIANT_TEST("joined: a row of houses each on its own ground, some higher than the last, falls one at a time") {
    Town t;
    // Steps of ground 1.5 m each, a house 8 m wide on each, wall to wall.
    std::vector<std::vector<EntityId>> houses;
    for (int k = 0; k < 4; ++k) {
        const double x = 8.0 * k, y = 1.5 * k;
        if (k > 0) {
            Entity e;
            e.shape = world::Shape::cube;
            e.transform.position = {x + 20.0, y - 0.75, 0.0};
            e.transform.scale = {48.0f, 1.5f, 40.0f};
            t.scene.add(e);
        }
        houses.push_back(t.tower(2, {x, y, 0.0}));
    }
    t.run(5);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(houses[0][i]);
    }
    t.out(ground);
    t.settle();
    t.run(300);
    for (const auto& h : houses) std::printf("  %zu down\n", t.down(h));
    GIANT_CHECK(t.down(houses[0]) > 100 && t.down(houses[1]) < 40 && t.top({8.0, 1.5, 0.0}) > 6.0 && t.down(houses[2]) == 0 && t.down(houses[3]) == 0);
    GIANT_CHECK(t.top({24.0, 4.5, 0.0}) > 6.0);
}

GIANT_TEST("joined: no more than so many pieces are one building, whole columns of it") {
    ScenePhysicsSettings few;
    few.joined_pieces = 300;
    Town t(few);
    std::vector<EntityId> all;
    for (int k = 0; k < 6; ++k) {
        for (const EntityId id : t.tower(3, {8.0 * k, 0.0, 0.0})) all.push_back(id);
    }
    t.run(5);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(all[i]);
    }
    t.out(ground);
    // (80 pieces a storey of 12 placements: 45 placements are 300. A wall struck past the first 300 begins another.)
    GIANT_CHECK(t.follow.stats().joined >= 36 && t.follow.stats().joined <= 2 * 45);
    t.run(400);
    std::printf("  %u joined, %zu down, %.1f m stands\n", t.follow.stats().joined, t.down(all), t.top({0.0, 0.0, 0.0}));
    GIANT_CHECK(t.follow.stats().joined > 30 && t.follow.stats().joined < all.size() && t.down(all) > 150);
}

GIANT_TEST("joined: a giant leaning on a wall wears it through as it does one standing by itself, its touch no new blow once joined") {
    std::array<int, 2> through{-1, -1};
    std::array<usize, 2> loose{};
    for (const bool joins : {false, true}) {
        Town t({}, joins);
        const std::vector<EntityId> a = t.tower(2);
        t.run(5);
        BodyDesc d;
        d.motion = Motion::kinematic;
        DVec3 at{4.45, 1.6, 0.0};
        d.position = at;
        d.parts.push_back({CapsuleShape{0.7f, 0.4f}});
        const BodyId shin = t.physics.add(d);
        t.physics.set_striker(shin, 600.0f);
        const auto push = [&](int steps) {
            for (int i = 0; i < steps; ++i) {
                at.x -= 0.5 / 60.0;
                t.physics.move_kinematic(shin, at, Quat{});
                t.run(1);
            }
        };
        int& first = through[joins ? 1 : 0];
        for (int i = 0; i < 240 && first < 0; ++i) {
            push(1);
            if (t.down(a) > 0) first = i;
        }
        push(10);
        loose[joins ? 1 : 0] = t.down(a);
        GIANT_CHECK((t.follow.stats().joined == a.size()) == joins);
    }
    std::printf("  through at step %d by itself, %d joined; %zu and %zu loose 10 steps on\n", through[0], through[1], loose[0], loose[1]);
    GIANT_CHECK(through[0] > 20 && std::abs(through[1] - through[0]) <= 15 && loose[1] <= loose[0] + 4);
}

GIANT_TEST("joined: a blow over a street takes each building once, and the same every time") {
    std::vector<usize> downs;
    std::vector<double> tops;
    for (int again = 0; again < 2; ++again) {
        Town t;
        std::vector<EntityId> all;
        for (int k = 0; k < 4; ++k) {
            for (const EntityId id : t.tower(3, {8.0 * k, 0.0, 0.0})) all.push_back(id);
        }
        t.run(5);
        (void)t.follow.impact({0.0, 1.0, -4.0}, 6.0f, 30000.0f);
        t.settle();
        t.run(200);
        downs.push_back(t.down(all));
        tops.push_back(t.top({0.0, 0.0, 0.0}));
    }
    std::printf("  %zu and %zu down, %.2f and %.2f m\n", downs[0], downs[1], tops[0], tops[1]);
    GIANT_CHECK(downs[0] == downs[1] && tops[0] == tops[1] && downs[0] > 20);
}

GIANT_TEST("joined: turned another way than the rest a wing holds and weighs what it does, and a house close by is not one with it") {
    // A house, a wing at 45 degrees touching its corner slabs, and another house at an angle, half a metre off.
    Town t;
    const std::vector<EntityId> a = t.tower(3);
    const std::vector<EntityId> wing = t.tower(3, {8.2, 0.0, 8.2}, 0.25f * k_pi);
    const std::vector<EntityId> close = t.tower(3, {0.0, 0.0, -10.6}, 0.3f);
    t.run(5);
    t.out({a[0]});
    t.settle();
    std::printf("  %u joined, %zu %zu %zu down\n", t.follow.stats().joined, t.down(a), t.down(wing), t.down(close));
    GIANT_CHECK(t.down(close) == 0 && t.follow.stats().joined < 108 && t.down(a) <= 12 && t.down(wing) == 0);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(wing[i]);
    }
    t.out(ground);
    t.settle();
    t.run(300);
    std::printf("  the wing's ground storey out: %zu %zu %zu down\n", t.down(a), t.down(wing), t.down(close));
    GIANT_CHECK(t.down(wing) > 200 && t.top({8.2, 0.0, 8.2}) < 6.0);
}

GIANT_TEST("joined: a roof set a little over its walls comes down with them, and one far over them is no part of it") {
    for (const double over : {0.2, 1.0}) {
        Town t;
        const std::vector<EntityId> a = t.tower(2);
        const EntityId roof = t.place("floor", {2.0, 6.4 + over, 2.0});
        t.run(5);
        std::vector<EntityId> ground;
        for (usize i = 0; i < 12; ++i) {
            if (i % 6 < 4) ground.push_back(a[i]);
        }
        t.out(ground);
        t.run(300);
        GIANT_CHECK(t.down(a) == 160 && t.down(roof) == (over < 0.5 ? 4u : 0u));
    }
}

GIANT_TEST("joined: what a terrace of nearly 4,000 pieces costs to join, and each blow on it after") {
    Town t;
    std::vector<EntityId> all;
    for (int k = 0; k < 8; ++k) {
        for (const EntityId id : t.tower(6, {8.0 * k, 0.0, 0.0})) all.push_back(id);
    }
    t.run(5);
    const auto took = [&](EntityId id, u32 piece) {
        const giant::test::Work work;
        const ScenePhysics::Strike s{id, piece, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f};
        (void)t.follow.strike(std::span<const ScenePhysics::Strike>(&s, 1));
        return work.ms();
    };
    const double first = took(all[0], 3);
    GIANT_CHECK(t.follow.stats().joined == all.size());
    std::vector<double> after, frames;
    for (usize k = 0; k < 40; ++k) {
        after.push_back(took(all[(k * 37) % all.size()], static_cast<u32>(k % 4)));
        const giant::test::Work work;
        t.run(1);
        frames.push_back(work.ms());
    }
    std::sort(after.begin(), after.end());
    std::sort(frames.begin(), frames.end());
    std::printf("  joined in %.1f ms; a blow %.1f ms (worst %.1f); a frame %.1f ms (worst %.1f)\n", first, after[20], after.back(), frames[20], frames.back());
    GIANT_CHECK(giant::test::in_time(first < 400.0 && after[20] < 100.0));
}

GIANT_TEST("joined: a storm of blows and edits leaves every placement with a body or its pieces, and nothing behind") {
    for (u32 seed = 1; seed <= 6; ++seed) {
        std::mt19937 rng(seed);
        const auto pick = [&rng](u32 n) { return static_cast<u32>(rng() % n); };
        Town t;
        if (seed % 2 == 0) t.scene.kits[1] = cut_slab();
        std::vector<EntityId> all;
        for (int k = 0; k < 4; ++k) {
            for (const EntityId id : t.tower(3, {8.0 * (k % 2) + 20.0 * (k / 2), 0.0, 0.0}, k == 3 ? 0.4f : 0.0f)) all.push_back(id);
        }
        t.run(5);
        std::vector<Entity> gone;
        std::vector<u32> did;
        for (int round = 0; round < 120; ++round) {
            const EntityId id = all[pick(static_cast<u32>(all.size()))];
            const u32 what = pick(9);
            did.push_back(what);
            Entity* e = what >= 2 && what <= 5 ? t.scene.modify(id) : nullptr;
            const float at = static_cast<float>(pick(1000)) * 0.03f;
            if (what == 0) (void)t.follow.impact({at, static_cast<double>(pick(9)), 0.0}, 1.0f + static_cast<float>(pick(3)), 30000.0f);
            if (what == 1) t.out({id}, 1 + pick(8));
            if (what == 2 && e != nullptr) e->transform.position.x += pick(2) == 0 ? 0.005 : 1.0;
            if (what == 3 && e != nullptr) e->material.base_color.x = 0.001f * static_cast<float>(pick(1000));
            if (what == 4 && e != nullptr) e->transform.scale.y = pick(2) == 0 ? 1.0f : 1.1f;
            if (what == 5 && e != nullptr) e->visible = !e->visible;
            if (what == 6) {
                if (const Entity* there = t.scene.find(id)) {
                    gone.push_back(*there);
                    t.scene.remove(id);
                }
            }
            if (what == 7 && !gone.empty()) {
                t.scene.add(gone.back());
                gone.pop_back();
            }
            if (what == 8 && pick(3) == 0) {
                world::Kit& k = t.scene.kits[pick(2)];
                const u32 how = pick(3);
                if (how == 0) k.joins = !k.joins;
                if (how == 1) k.breakable = !k.breakable;
                if (how == 2) k.strength = k.strength > 0.0f ? 0.0f : 2000.0f;
            }
            t.run(1 + static_cast<int>(pick(12)));
            const ScenePhysicsStats s = t.follow.stats();
            if (s.refused != 0 && s.waiting == 0) {
                std::printf("  seed %u round %d: %u refused after", seed, round, s.refused);
                for (const u32 d : did) std::printf(" %u", d);
                std::printf("\n");
                GIANT_CHECK(false);
                return;
            }
        }
        t.follow.reset_poses();
        t.run(5);
        ScenePhysicsStats s = t.follow.stats();
        GIANT_CHECK(s.joined == 0 && s.broken_kits == 0 && s.loose_pieces == 0 && s.rubble == 0 && s.flying == 0 && s.refused == 0 && s.bends == 0);
        // And what is left of it all breaks as ever.
        for (world::Kit& k : t.scene.kits) k.joins = k.breakable = true;
        t.run(3);
        for (const double x : {0.0, 8.0, 20.0, 28.0}) (void)t.follow.impact({x, 1.5, 0.0}, 12.0f, 1.0e7f);
        t.run(400);
        GIANT_CHECK(t.follow.stats().joined > 1 && t.follow.stats().refused == 0);
        for (const double x : {0.0, 8.0, 20.0, 28.0}) GIANT_CHECK(t.top({x, 0.0, 0.0}) < 6.0);
        t.follow.reset_poses();
        t.run(5);
        GIANT_CHECK(t.physics.size() == t.scene.size());
        for (const Entity& one : t.scene.entities()) GIANT_CHECK(t.follow.body_of(one.id) != k_no_body);
    }
}

GIANT_TEST("joined: kits told to join after their placements were made do, and after stopping so does what came back") {
    Town t({}, false);
    const std::vector<EntityId> a = t.tower(3);
    t.run(5);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(a[i]);
    }
    for (world::Kit& k : t.scene.kits) k.joins = true;
    t.run(3);
    // One streamed out and back while it is broken; stopped; then again.
    t.out({a[5]}, 1);
    t.run(3);
    const Entity one = *t.scene.find(a[1]);
    t.scene.remove(a[1]);
    t.run(3);
    t.scene.add(one);
    t.run(3);
    GIANT_CHECK(t.follow.stats().joined == a.size());
    for (int again = 0; again < 2; ++again) {
        t.follow.reset_poses();
        GIANT_CHECK(t.follow.stats().joined == 0);
        t.out(ground);
        GIANT_CHECK(t.follow.stats().joined == a.size());
        t.run(300);
        GIANT_CHECK(t.down(a) == 240 && t.top({0.0, 0.0, 0.0}) < 5.0);
    }
}

GIANT_TEST("joined: a wall upstairs askew by a cupboard, or a cupboard under the ceiling, holds nothing up") {
    Town t;
    std::vector<world::KitPiece> bar{cube({-1.0, 1.4, 0.0}, {2.0f, 2.8f, 0.2f}), cube({1.0, 1.4, 0.0}, {2.0f, 2.8f, 0.2f})};
    t.scene.kits.push_back(kit("bar", bar));
    std::vector<EntityId> a = t.tower(2);
    a.push_back(t.place("bar", {0.0, 3.2, 0.0}, 0.25f * k_pi));
    for (const DVec3& at : {DVec3{0.9, 3.2 + 0.5, 0.9}, DVec3{-0.9, 3.2 + 1.45, -0.9}, DVec3{2.5, 0.0 + 1.45, 2.5}}) {
        Entity e;
        e.shape = world::Shape::cube;
        e.transform.position = at;
        e.transform.scale = {0.8f, at.y > 4.0 || at.y < 2.0 ? 2.9f : 1.0f, 0.8f};
        t.scene.add(e);
    }
    t.run(5);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(a[i]);
    }
    t.out(ground);
    t.settle();
    t.run(300);
    std::printf("  %zu of 162 down\n", t.down(a));
    GIANT_CHECK(t.down(a) >= 155);
}

GIANT_TEST("joined: storeys left hanging over a blown-out corner of a block of separate pieces come down, the rest stands") {
    // An L of three rooms 8 m square, four storeys, walls round the outside only: the floors run
    // through. (The weighing by itself lets the corner hang by them from the two wings.)
    Town t;
    const int storeys = 4;
    std::vector<EntityId> all, corner_low, corner_far, wings;
    for (int s = 0; s < storeys; ++s) {
        const double y = 3.2 * s;
        const auto wall = [&](double x, double z, bool along_z) { return t.place("wall", {x, y, z}, along_z ? 0.5f * k_pi : 0.0f); };
        for (const double u : {-2.0, 2.0}) {
            // The corner room about 0,0; a wing about 8,0 and one about 0,8.
            const EntityId south = wall(u, -3.9, false), west = wall(-3.9, u, true);
            if (s < 2) corner_low.insert(corner_low.end(), {south, west});
            if (s >= 2 && u < 0.0) corner_far.insert(corner_far.end(), {south, west});
            all.insert(all.end(), {south, west});
            for (const EntityId id : {wall(8.0 + u, -3.9, false), wall(8.0 + u, 3.9, false), wall(11.9, u, true), wall(-3.9, 8.0 + u, true),
                                      wall(3.9, 8.0 + u, true), wall(u, 11.9, false)}) {
                wings.push_back(id);
                all.push_back(id);
            }
            for (const double v : {-2.0, 2.0}) {
                for (const DVec3& room : {DVec3{0.0, 0.0, 0.0}, DVec3{8.0, 0.0, 0.0}, DVec3{0.0, 0.0, 8.0}}) {
                    all.push_back(t.place("floor", {room.x + u, y + 3.0, room.z + v}));
                }
            }
        }
    }
    t.run(5);
    t.out(corner_low); // (the corner's outer walls, two storeys of them)
    t.run(20);
    GIANT_CHECK(t.follow.stats().joined == all.size());
    t.settle();
    t.run(200);
    const ScenePhysicsStats s = t.follow.stats();
    std::printf("  %zu of the far corner's 32 down, %zu of the wings' %zu, %u joints gave\n", t.down(corner_far), t.down(wings), wings.size() * 8,
                s.bonds_gave);
    GIANT_CHECK(t.down(corner_far) == corner_far.size() * 8);
    // (Down: each well under where it hung; what fell may lean on the wings or stand on end.)
    double least = 1.0e9;
    usize seen = 0;
    for (const EntityId id : corner_far) {
        const auto poses = t.follow.piece_poses().find(id);
        if (poses == t.follow.piece_poses().end()) continue;
        seen += poses->second.size();
        for (const PiecePose& p : poses->second) least = std::min(least, t.scene.find(id)->transform.position.y - p.at.position.y);
    }
    std::printf("  the least of them fell %.1f m\n", least);
    GIANT_CHECK(seen == corner_far.size() * 8 && least > 2.0); // (one may lie on the stub of the floor below)
    // The wings stand to their roofs, and nothing is left weighing.
    GIANT_CHECK(t.down(wings) == 0 && s.straining == 0);
    GIANT_CHECK(t.top({10.0, 0.0, 0.0}) > 12.5 && t.top({0.0, 0.0, 10.0}) > 12.5);
}

GIANT_TEST("joined: what is made after the first blow is of the building too, and falls with it") {
    Town t;
    std::vector<EntityId> a = t.tower(2);
    t.run(5);
    t.out({a[0]}, 1);
    t.run(5);
    const usize had = t.follow.stats().joined;
    // The third storey arrives, a wall and a floor at a time.
    std::vector<EntityId> late;
    for (const float u : {-2.0f, 2.0f}) {
        late.push_back(t.place("wall", {u, 6.4, 3.9}));
        t.run(1);
        late.push_back(t.place("wall", {u, 6.4, -3.9}));
        late.push_back(t.place("floor", {u, 9.4, 2.0}));
        t.run(1);
        late.push_back(t.place("floor", {u, 9.4, -2.0}));
    }
    t.run(5);
    std::printf("  %zu and then %u joined\n", had, t.follow.stats().joined);
    GIANT_CHECK(had == a.size() && t.follow.stats().joined == a.size() + late.size() && t.down(late) == 0);
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(a[i]);
    }
    t.out(ground);
    t.run(300);
    GIANT_CHECK(t.down(late) == 4 * 8 + 4 * 4 && t.down(a) == 160 && t.top({}) < 5.0);
    for (const EntityId id : late) {
        for (const PiecePose& p : t.follow.piece_poses().at(id)) GIANT_CHECK(p.piece < 8);
    }
    t.follow.reset_poses();
    GIANT_CHECK(t.down(a) == 0 && t.down(late) == 0 && t.follow.stats().joined == 0);
}

GIANT_TEST("joined: a kit made stronger, or changed while one of it is away, is as it is now") {
    Town t;
    const std::vector<EntityId> a = t.tower(2);
    t.run(5);
    t.out({a[0]}, 1);
    t.run(3);
    t.scene.kits[0].strength = 1.0e7f;
    t.run(2);
    const ScenePhysics::Strike s{a[2], 0, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f};
    GIANT_CHECK(t.follow.strike(std::span<const ScenePhysics::Strike>(&s, 1))[0] == 0 && t.down(a[2]) == 0);
    const Entity gone = *t.scene.find(a[4]); // (a floor)
    t.scene.remove(a[4]);
    t.run(3);
    t.scene.kits[1].pieces.pop_back();
    t.run(3);
    t.scene.add(gone);
    t.run(5);
    t.out({a[4]}, 4);
    for (const PiecePose& p : t.follow.piece_poses().at(a[4])) GIANT_CHECK(p.piece < 3);
}

GIANT_TEST("joined: two big blows going on at once each take a building once") {
    ScenePhysicsSettings how;
    how.blow_pieces = 40; // (the rest of each over the next steps)
    std::vector<usize> downs;
    for (int again = 0; again < 2; ++again) {
        Town t(how);
        const std::vector<EntityId> a = t.tower(3), b = t.tower(3, {30.0, 0.0, 0.0});
        for (world::Kit& k : t.scene.kits) k.strength = 9000.0f; // (one blow does not break what is far from it)
        t.run(5);
        const auto wear = [&] { return t.down(a) + t.down(b); };
        (void)t.follow.impact({15.0, 1.0, 0.0}, 25.0f, 30000.0f);
        if (again == 1) (void)t.follow.impact({15.0, 1.0, 0.0}, 0.5f, 1.0f); // (nothing, but it is another blow)
        t.run(200);
        downs.push_back(wear());
    }
    std::printf("  %zu and %zu down\n", downs[0], downs[1]);
    GIANT_CHECK(downs[0] == downs[1]);
}

GIANT_TEST("joined: a wall dragged about for minutes beside a broken building costs a frame no more than at first, and is one of it once put down") {
    Town t;
    const std::vector<EntityId> a = t.tower(3);
    t.run(5);
    t.out({a[0]}, 1);
    t.run(60);
    const usize was = t.down(a);
    const DVec3 home = t.scene.find(a[1])->transform.position;
    std::array<double, 2> worst{};
    for (int i = 0; i < 400; ++i) {
        // (Dragged, with a rest now and then: it is of the building at each.)
        t.scene.modify(a[1])->transform.position.x = home.x + 0.002 * (i % 7);
        const giant::test::Work work;
        t.run(i % 10 == 9 ? 20 : 1);
        const double ms = work.ms();
        if (i < 100 || i >= 300) worst[i < 100 ? 0 : 1] += ms;
        if (i % 10 == 9) GIANT_CHECK(t.follow.stats().joined == a.size());
    }
    std::printf("  %.1f ms the first hundred moves, %.1f the last\n", worst[0], worst[1]);
    GIANT_CHECK(giant::test::in_time(worst[1] < 2.0 * worst[0] + 20.0));
    GIANT_CHECK(t.down(a) == was && t.follow.stats().refused == 0);
    // All of its ground storey out: nothing is held up by where the wall was.
    std::vector<EntityId> ground;
    for (usize i = 0; i < 12; ++i) {
        if (i % 6 < 4) ground.push_back(a[i]);
    }
    t.out(ground);
    t.run(400);
    GIANT_CHECK(t.down(a) == 240 && t.top({0.0, 0.0, 0.0}) < 5.0);
}

GIANT_TEST("joined: a wall nudged beside a broken one does not rest on itself where it was") {
    for (const bool nudged : {false, true}) {
        Town t;
        const EntityId a = t.place("wall", {0.0, 0.0, 0.0}), b = t.place("wall", {4.0, 0.0, 0.0});
        t.run(5);
        t.out({a}, 1);
        t.run(5);
        if (nudged) t.scene.modify(b)->transform.position.x += 0.005;
        t.run(30);
        GIANT_CHECK(t.follow.stats().joined == 2);
        t.out({a});
        t.out({b}, 4);
        t.run(300);
        GIANT_CHECK(t.down(a) == 8 && t.down(b) == 8);
    }
}

GIANT_TEST("joined: a giant leaning wears a wall through no sooner while other parts of the building are taken out and put back") {
    std::array<int, 2> through{-1, -1};
    for (const bool stirred : {false, true}) {
        Town t;
        const std::vector<EntityId> a = t.tower(3);
        t.run(5);
        t.out({a[13]}, 1); // (upstairs: one building from the first)
        t.run(30);
        const usize was = t.down(a);
        BodyDesc d;
        d.motion = Motion::kinematic;
        DVec3 at{4.45, 1.6, 0.0};
        d.position = at;
        d.parts.push_back({CapsuleShape{0.7f, 0.4f}});
        const BodyId shin = t.physics.add(d);
        t.physics.set_striker(shin, 600.0f);
        const Entity floor = *t.scene.find(a.back());
        for (int i = 0; i < 240 && through[stirred ? 1 : 0] < 0; ++i) {
            if (stirred && i % 6 == 0) t.scene.remove(floor.id);
            if (stirred && i % 6 == 3) t.scene.add(floor);
            at.x -= 0.5 / 60.0;
            t.physics.move_kinematic(shin, at, Quat{});
            t.run(1);
            if (t.down(a) > was) through[stirred ? 1 : 0] = i;
        }
    }
    std::printf("  through at step %d, %d with a floor taken out and put back all the while\n", through[0], through[1]);
    GIANT_CHECK(through[0] > 20 && std::abs(through[1] - through[0]) <= 15);
}

GIANT_TEST("joined: what comes to touch only a wall that was away and is back, or is moved onto the walls, is of the building") {
    for (const bool moved : {false, true}) {
        Town t;
        const EntityId a = t.place("wall", {0.0, 0.0, 0.0}), b = t.place("wall", {4.0, 0.0, 0.0});
        EntityId floor = moved ? t.place("floor", {30.0, 3.0, 0.0}) : 0;
        t.run(5);
        t.out({a}, 1);
        t.run(5);
        const Entity gone = *t.scene.find(b);
        t.scene.remove(b);
        t.run(3);
        t.scene.add(gone);
        t.run(3);
        if (moved) t.scene.modify(floor)->transform.position.x = 4.5;
        else floor = t.place("floor", {4.5, 3.0, 0.0});
        t.run(30);
        GIANT_CHECK(t.follow.stats().joined == 3);
        t.out({a, b});
        t.run(300);
        GIANT_CHECK(t.down(floor) == 4 && t.top({4.5, 0.0, 0.0}) < 1.5);
    }
}

GIANT_TEST("joined: a tower cut small comes down storey by storey, not as a cloud") {
    // Three towers, the blasts at their feet a hand's breadth apart. (How a tower falls hangs on the last digit: over
    // 292 falls the pieces of its upper storeys astray were 0% to 1% in most, and past these limits in 1 of 100 at
    // two seconds and in 4 of 100 at ten, where a storey slid off the heap whole. So that is asked of the middle one
    // of the three, not of each.)
    constexpr usize storeys = 5;
    std::vector<double> falling, astray, top;
    for (const double aside : {0.0, 0.05, 0.1}) {
        Town town;
        cut_fine(town.scene.kits);
        const std::vector<EntityId> parts = town.tower(static_cast<int>(storeys));
        const usize a_storey = parts.size() / storeys;
        town.run(3);
        while (town.follow.entities_waiting()) town.run(1);
        for (const double x : {-4.0, 0.0, 4.0}) {
            for (const double z : {-4.6, 4.6}) town.follow.impact({x + aside, 1.0, z}, 4.76f, 30000.0f);
        }
        // How high a storey's pieces are, and the share of them more than a metre out over the tower's foot.
        const auto storey = [&](usize s) {
            double high = 0.0;
            usize out = 0, n = 0;
            for (usize i = s * a_storey; i < (s + 1) * a_storey; ++i) {
                const auto it = town.follow.piece_poses().find(parts[i]);
                if (it == town.follow.piece_poses().end()) continue;
                for (const auto& p : it->second) {
                    high += p.at.position.y;
                    out += std::max(std::fabs(p.at.position.x), std::fabs(p.at.position.z)) > 5.0 ? 1u : 0u;
                    ++n;
                }
            }
            const double all = static_cast<double>(std::max<usize>(n, 1));
            return std::pair{high / all, static_cast<double>(out) / all};
        };
        const auto print = [&](double seconds) {
            std::printf("       %.1f s:", seconds);
            for (usize s = 0; s < storeys; ++s) std::printf(" %.1f m (%.0f%% out)", storey(s).first, 100.0 * storey(s).second);
            const auto now = town.follow.stats();
            std::printf(", chunks %u, loose %u, rubble %u\n", now.chunks, now.loose_pieces, now.rubble);
        };
        town.run(60);
        print(1.0);
        for (usize s = 1; s < storeys; ++s) GIANT_CHECK(storey(s).first > storey(s - 1).first + 1.0); // each still over the last
        town.run(60);
        print(2.0);
        falling.push_back((storey(2).second + storey(3).second + storey(4).second) / 3.0);
        town.run(480);
        print(10.0);
        astray.push_back(0.5 * (storey(2).second + storey(3).second));
        top.push_back(storey(storeys - 1).first);
    }
    std::sort(falling.begin(), falling.end());
    std::sort(astray.begin(), astray.end());
    std::sort(top.begin(), top.end());
    GIANT_CHECK(falling[1] < 0.05); // coming down over where it stood
    // (In bodies of 256 pieces and grown any way round, a fifth of these two were thrown out.)
    GIANT_CHECK(astray[1] < 0.1);
    GIANT_CHECK(top[1] < 6.0); // (it stood at 14 m)
}

GIANT_TEST("joined: whatever fell upstairs or next door comes down when that goes, after loading too and with no rays left") {
    for (const u32 rays : {4096u, 40u}) {
        for (const bool joins : {true, false}) {
            ScenePhysicsSettings how;
            how.rubble_rays = rays;
            Town t(how, joins);
            cut_fine(t.scene.kits);
            std::vector<EntityId> all;
            for (const double x : {-5.0, 5.0}) {
                for (const double z : {-5.0, 5.0}) {
                    for (const EntityId id : t.tower(3, {x, 0.0, z})) all.push_back(id);
                }
            }
            t.run(5);
            while (t.follow.entities_waiting()) t.run(1);
            for (int round = 0; round < 6; ++round) {
                const double x = round % 2 == 0 ? -7.0 : 4.0, z = round % 3 == 0 ? 6.0 : -3.0;
                t.follow.impact({x, 4.0 + 1.5 * (round % 4), z}, 2.0f, 60000.0f);
                t.run(60);
            }
            // The highest that lies or flies, and how many lie higher over anything than rubble heaps up.
            const auto high = [&](const char* when) {
                double top = 0.0;
                usize over = 0;
                for (const EntityId id : all) {
                    const auto it = t.follow.piece_poses().find(id);
                    if (it == t.follow.piece_poses().end()) continue;
                    for (const auto& p : it->second) {
                        if (p.split) continue;
                        top = std::max(top, p.at.position.y);
                        const auto under = t.physics.raycast(p.at.position + DVec3{0.0, 0.1, 0.0}, {0.0f, -1.0f, 0.0f}, 100.0);
                        const bool up = under && p.at.position.y - under->point.y > 1.5;
                        over += up ? 1u : 0u;
                    }
                }
                const auto now = t.follow.stats();
                std::printf("       %u rays, %s, %s: the highest at %.1f m, %zu in the air; joined %u, loose %u, rubble %u\n", rays,
                            joins ? "joined" : "each alone", when, top, over, now.joined, now.loose_pieces, now.rubble);
                return over;
            };
            (void)high("wrecked");
            world::Damage kept;
            for (const world::KeptKit& k : t.follow.damage()) kept[world::cell_of(k.position)].kits.push_back(k);
            for (auto& [c, d] : kept) {
                world::sort_damage(d);
                t.scene.set_damage(c, d);
            }
            t.run(5);
            while (t.follow.entities_waiting()) t.run(1);
            for (int round = 0; round < 2; ++round) {
                t.follow.impact({0.0, 0.0, 0.0}, 100.0f, 9.0e6f);
                t.run(400);
            }
            GIANT_CHECK(high("then all struck") == 0);
        }
    }
}

GIANT_TEST("joined: rubble on the roof next door, chips a save has there too, comes down when that roof is broken, or taken away") {
    for (const int how_goes : {0, 1, 2}) { // broken; deleted; saved, loaded, broken
        ScenePhysicsSettings how;
        how.max_loose = 8; // (nearly all of it rubble)
        Town t(how, false);
        cut_fine(t.scene.kits);
        cut_fine(t.scene.kits); // (chips, too small to be lain on)
        const std::vector<EntityId> high = t.tower(3), low = t.tower(1, {9.0, 0.0, 0.0});
        t.run(5);
        while (t.follow.entities_waiting()) t.run(1);
        t.follow.impact({0.0, 8.0, 0.0}, 7.0f, 60000.0f);
        t.run(240);
        const auto on_roof = [&](double over) { // of the tower's, past its own walls
            usize n = 0;
            for (const EntityId id : high) {
                const auto it = t.follow.piece_poses().find(id);
                if (it == t.follow.piece_poses().end()) continue;
                for (const auto& p : it->second) n += !p.split && p.at.position.x > 5.5 && p.at.position.y > over ? 1u : 0u;
            }
            return n;
        };
        const usize lay = on_roof(3.0);
        if (how_goes == 2) {
            world::Damage kept;
            for (const world::KeptKit& k : t.follow.damage()) kept[world::cell_of(k.position)].kits.push_back(k);
            for (auto& [c, d] : kept) {
                world::sort_damage(d);
                t.scene.set_damage(c, d);
            }
            t.run(5);
            while (t.follow.entities_waiting()) t.run(1);
            GIANT_CHECK(on_roof(3.0) == lay);
        }
        if (how_goes == 1) {
            for (const EntityId id : low) t.scene.remove(id);
        } else {
            t.out(low, 512);
        }
        t.run(300);
        std::printf("       %s: %zu on the roof, then %zu over 2 m\n", how_goes == 0 ? "broken" : how_goes == 1 ? "taken away" : "loaded, broken", lay, on_roof(2.0));
        GIANT_CHECK(lay > 20 && on_roof(2.0) == 0);
    }
}

GIANT_TEST("joined: a guest of the scene is solid and breaks as a placed kit does, and by itself") {
    Town t;
    const auto guest = [&](u64 n, const DVec3& at) {
        Entity e;
        e.id = world::k_guest_entity_base + n;
        e.shape = world::Shape::kit;
        e.kit = "wall";
        e.transform.position = at;
        t.scene.put_guest(e);
        return e.id;
    };
    const EntityId placed = t.place("wall", {-4.0, 0.0, 0.0});
    const EntityId a = guest(1, {0.0, 0.0, 0.0}), b = guest(2, {4.0, 0.0, 0.0});
    (void)t.scene.take_changes();
    t.follow.sync(t.scene, {}, true); // (a full look finds them)
    t.run(3);
    GIANT_CHECK(t.top({0.0, 0.0, 0.0}) > 2.9 && t.top({4.0, 0.0, 0.0}) > 2.9);
    t.out({a});
    t.settle();
    // (Side by side and touching, they would be one building, were they placed.)
    GIANT_CHECK(t.down(a) == 8 && t.down(b) == 0 && t.down(placed) == 0 && t.follow.stats().joined == 0);
    GIANT_CHECK(t.scene.remove_guest(b));
    t.run(3);
    GIANT_CHECK(t.top({4.0, 0.0, 0.0}) < 1.0 && t.down(a) == 8);
}

GIANT_TEST("joined: a window set in walls that break keeps glass round its hole; on a sill alone, only the jagged strip") {
    // A pane of 8 x 8 shards of 25 cm over a sill 1 m high; jambs and a lintel about it or not, all kits that break.
    struct Left {
        usize down = 0, low = 0, high = 0, joined = 0;
        u32 slabs = 0;
    };
    struct Set {
        bool jambs = false, lintel = false;
        float gap = 0.005f;    // between the pane and its jambs and lintel (5 mm over the sill always)
        float turned = 0.0f;   // all of it, about y
        bool sill_first = false; // a chip off the sill first: the building is in the sill's frame, the pane a quarter turn to it
        bool sill_out = false;   // after the blow, the sill knocked out
        bool lintel_too = false; // the lintel struck in the same blow as the pane
    };
    const auto broke = [](const Set& set, u32 struck) {
        Town town;
        // (The pane's kit runs along z: it is placed a quarter turn to the walls.)
        std::vector<world::KitPiece> glass;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) glass.push_back(cube({0.0, 0.25 * y + 0.125, 0.875 - 0.25 * x}, {0.01f, 0.25f, 0.25f}, world::Surface::glass));
        }
        town.scene.kits.push_back(kit("pane", std::move(glass)));
        town.scene.kits.push_back(kit("sill", {cube({-0.6, 0.5, 0.0}, {1.2f, 1.0f, 0.2f}, world::Surface::brick), cube({0.6, 0.5, 0.0}, {1.2f, 1.0f, 0.2f}, world::Surface::brick),
                                               cube({-1.5, 0.1, 0.0}, {0.6f, 0.2f, 0.2f}, world::Surface::brick)}));
        town.scene.kits.push_back(kit("jamb", {cube({0.0, 1.5, 0.0}, {0.2f, 3.0f, 0.2f}, world::Surface::brick)}));
        town.scene.kits.push_back(kit("lintel", {cube({0.0, 0.1, 0.0}, {2.0f, 0.2f, 0.2f}, world::Surface::brick)}));
        const Quat way = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, set.turned);
        const auto put = [&](const char* name, const Vec3& to, float more = 0.0f) {
            const Vec3 there = rotate(way, to);
            return town.place(name, DVec3{10.0, 0.0, 5.0} + DVec3{there.x, there.y, there.z}, set.turned + more);
        };
        const EntityId sill = put("sill", {0.0f, 0.0f, 0.0f});
        const EntityId pane = put("pane", {0.0f, 1.005f, 0.0f}, 0.5f * k_pi);
        EntityId lintel = 0;
        if (set.jambs) {
            put("jamb", {-1.1f - set.gap, 0.0f, 0.0f});
            put("jamb", {1.1f + set.gap, 0.0f, 0.0f});
        }
        if (set.lintel) lintel = put("lintel", {0.0f, 3.005f + set.gap, 0.0f});
        town.run(5);
        if (set.sill_first) {
            std::vector<ScenePhysics::Strike> chip{{sill, 2, 1.0e4f, {0.0f, 0.0f, 1.0f}, 0.0f}};
            town.follow.strike(chip);
            town.run(30);
        }
        std::vector<ScenePhysics::Strike> blow{{pane, struck, 1.0e4f, rotate(way, Vec3{0.0f, 0.0f, 1.0f}), 0.0f}};
        if (set.lintel_too) blow.push_back({lintel, 0, 1.0e6f, rotate(way, Vec3{0.0f, 0.0f, 1.0f}), 0.0f});
        town.follow.strike(blow);
        Left l;
        town.run(2);
        l.slabs = town.follow.stats().chunks;
        town.settle();
        town.run(120);
        if (set.sill_out) {
            town.out({sill}, 2);
            town.settle();
            town.run(120);
        }
        l.joined = town.follow.stats().joined;
        const auto it = town.follow.piece_poses().find(pane);
        if (it == town.follow.piece_poses().end()) return l;
        for (const PiecePose& p : it->second) {
            ++l.down;
            l.low += p.piece < 8 ? 1u : 0u;
            l.high += p.piece >= 56 ? 1u : 0u;
        }
        return l;
    };
    const u32 middle = 4 * 8 + 4, top = 7 * 8 + 4;
    for (const float turned : {0.0f, 0.9f}) {          // (along the axes, and askew)
        for (const bool sill_first : {false, true}) { // (in the pane's own frame, and a quarter turn to it)
            Set set;
            set.turned = turned;
            set.sill_first = sill_first;
            // In its opening: the hole of the blow and no more; what is left hangs between the walls.
            Set opening = set;
            opening.jambs = opening.lintel = true;
            const Left framed = broke(opening, middle);
            GIANT_CHECK(framed.joined == 5 && framed.down == 9 && framed.low == 0 && framed.high == 0);
            // The same with its jambs and lintel 3 cm off (the sill 5 mm), or the pane set 3 cm into them.
            for (const float gap : {0.03f, -0.03f}) {
                Set uneven = opening;
                uneven.gap = gap;
                GIANT_CHECK(broke(uneven, middle).down == framed.down);
            }
            // On a sill and nothing else (a balustrade of glass): the jagged row at the sill stays, the rest comes
            // down shard by shard, wherever it was struck.
            for (const u32 struck : {middle, top}) {
                const Left on_sill = broke(set, struck);
                GIANT_CHECK(on_sill.joined == 2 && on_sill.down == 56 && on_sill.low == 0 && on_sill.high == 8 && on_sill.slabs == 0);
            }
            // A sill and a lintel: it hangs between them.
            Set two = set;
            two.lintel = true;
            GIANT_CHECK(broke(two, middle).down == framed.down);
            // Its lintel brought down by the same blow: on the sill alone from then.
            Set unroofed = two;
            unroofed.lintel_too = true;
            GIANT_CHECK(broke(unroofed, middle).down == 56);
            // The sill knocked out from under each: in its opening the jambs and the lintel still hold it; with
            // nothing else, all of it comes down.
            Set no_sill = opening;
            no_sill.sill_out = true;
            GIANT_CHECK(broke(no_sill, middle).down == framed.down);
            Set none = set;
            none.sill_out = true;
            GIANT_CHECK(broke(none, middle).down == 64);
            std::printf("  turned %.1f, sill first %d: in its opening %zu of 64 down\n", static_cast<double>(turned), sill_first, framed.down);
        }
    }
}

GIANT_TEST("joined: a house of brick walls cut aslant loses the piece struck out of each and few more, turned or not") {
    usize struck = 0;
    std::array<usize, 2> down{};
    for (usize way = 0; way < 2; ++way) {
        for (u32 seed = 1; seed <= 3; ++seed) {
            const world::Kit cut = cut_wall(seed);
            for (u32 i = 0; i < 12; i += 2) {
                Town t;
                t.scene.kits[0].pieces = cut.pieces;
                const std::vector<EntityId> house = t.tower(2, {}, way == 0 ? 0.0f : 0.6f);
                t.run(5);
                std::vector<ScenePhysics::Strike> blow;
                for (usize w = 0; w < 12; ++w) {
                    if (w % 6 < 4) blow.push_back({house[w], i, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f});
                }
                t.follow.strike(blow);
                t.settle();
                struck += blow.size();
                down[way] += t.down(house);
            }
        }
    }
    std::printf("  %zu struck out, %zu down, %zu turned\n", struck, down[0], down[1]);
    for (const usize d : down) GIANT_CHECK(d * 2 >= struck && d * 2 < struck + struck / 4);
}

GIANT_TEST("joined: light blows all along a hall's wall take nothing of the wide floor over it") {
    // 32 by 16 m, two storeys, walls round the outside only: a way out to the floor's middle a metre longer drops no
    // piece there; and where a wall is cracked all over its hole (the last, struck harder) the floor lies on it still.
    usize walls = 0, floors = 0, rounds = 0;
    for (const u32 seed : {1u, 2u, 3u, 4u, 5u, 6u, 23u}) {
        Town t;
        t.scene.kits[0].pieces = cut_wall(seed).pieces;
        t.scene.kits[1].pieces = cut_floor(seed + 20).pieces;
        std::vector<EntityId> wall, floor;
        for (int s = 0; s < 2; ++s) {
            const double y = 3.2 * s;
            for (int x = 0; x < 8; ++x) {
                for (const double z : {0.0, 16.0}) wall.push_back(t.place("wall", {4.0 * x + 2.0, y, z}));
                for (int z = 0; z < 4; ++z) floor.push_back(t.place("floor", {4.0 * x + 2.0, y + 3.0, 4.0 * z + 2.0}));
            }
            for (int z = 0; z < 4; ++z) {
                for (const double x : {0.0, 32.0}) wall.push_back(t.place("wall", {x, y, 4.0 * z + 2.0}, 0.5f * k_pi));
            }
        }
        t.run(5);
        std::mt19937 rng(seed);
        const auto by = [&](double most) { return (static_cast<double>(rng() % 1001u) * 0.002 - 1.0) * most; };
        for (int x = 0; x < 8; ++x) (void)t.follow.impact({4.0 * x + 2.0 + by(1.5), 1.6 + by(0.8), 0.0}, 0.7f, seed == 23 ? 2500.0f : 1500.0f);
        t.settle();
        t.run(30);
        ++rounds;
        walls += t.down(wall);
        floors += t.down(floor);
    }
    std::printf("  %zu halls: %zu pieces of the walls down, %zu of the floors\n", rounds, walls, floors);
    GIANT_CHECK(walls >= rounds * 4 && walls < rounds * 8 * 3 && floors == 0);
}

GIANT_TEST("joined: a wall moved away holds up the floor it left no more") {
    // A hall 24 by 16 m with a row of walls through its middle, one of them broken; the row moved beside the outer wall.
    Town t;
    std::vector<EntityId> row, floor;
    for (int x = 0; x < 6; ++x) {
        for (const double z : {0.0, 16.0}) (void)t.place("wall", {4.0 * x + 2.0, 0.0, z});
        row.push_back(t.place("wall", {4.0 * x + 2.0, 0.0, 8.0}));
        for (int z = 0; z < 4; ++z) floor.push_back(t.place("floor", {4.0 * x + 2.0, 3.0, 4.0 * z + 2.0}));
    }
    for (int z = 0; z < 4; ++z) {
        for (const double x : {0.0, 24.0}) (void)t.place("wall", {x, 0.0, 4.0 * z + 2.0}, 0.5f * k_pi);
    }
    t.run(5);
    t.out({row[2]}, 1);
    t.settle();
    GIANT_CHECK(t.down(row) == 1 && t.down(floor) == 0);
    for (const EntityId id : row) {
        t.scene.modify(id)->transform.position.z = 0.25;
    }
    t.run(5);
    t.out({row[4]}, 1);
    t.settle();
    t.run(60);
    std::printf("  %zu of the floor's 96 down\n", t.down(floor));
    GIANT_CHECK(t.down(floor) >= 4);
}

GIANT_TEST("joined: pieces cut with gaps hang together as before: whole, and with one of them out") {
    // A wall by itself.
    usize struck = 0, all = 0;
    for (u32 seed = 1; seed <= 3; ++seed) {
        const world::Kit cut = cut_wall(seed, 0.03f);
        for (u32 i = 0; i < 12; ++i) {
            if (is_foot(cut.pieces[i])) continue;
            Town t;
            t.scene.kits[0].pieces = cut.pieces;
            const EntityId one = t.place("wall", {});
            t.run(5);
            t.follow.strike(std::vector<ScenePhysics::Strike>{{one, i, 1.0e6f, {0.0f, 0.0f, 1.0f}, 2.0f}});
            t.settle();
            ++struck;
            all += t.down(one);
        }
    }
    std::printf("  %zu struck out, %zu down in all\n", struck, all);
    GIANT_CHECK(struck > 12 && all < struck * 2);
    // A floor of three leaning pieces over two walls, the middle one on neither: a panel out of a wall leaves it.
    Town t;
    t.scene.kits[1].pieces = {outlined({{-2, -2}, {-1.03f, -2}, {-0.03f, 2}, {-2, 2}}, true, world::Surface::concrete),
                              outlined({{-1, -2}, {0, -2}, {1, 2}, {0, 2}}, true, world::Surface::concrete),
                              outlined({{0.03f, -2}, {2, -2}, {2, 2}, {1.03f, 2}}, true, world::Surface::concrete)};
    const EntityId left = t.place("wall", {-1.9, 0.0, 0.0}, 0.5f * k_pi), right = t.place("wall", {1.9, 0.0, 0.0}, 0.5f * k_pi);
    const EntityId floor = t.place("floor", {0.0, 3.0, 0.0});
    t.run(5);
    t.follow.strike(std::vector<ScenePhysics::Strike>{{left, 1, 1.0e6f, {1.0f, 0.0f, 0.0f}, 2.0f}});
    t.settle();
    GIANT_CHECK(t.down(left) == 1 && t.down(right) == 0 && t.down(floor) == 0);
}
