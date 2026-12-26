// Meshes in the physics world: triangles as they are (TriangleShape), and the
// scene's mesh entities by the shapes given (ScenePhysics::set_mesh_shapes).
#include "giant/sim/scene_physics.h"

#include "giant_test.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <random>

using namespace giant;
using namespace giant::sim;
using world::Entity;
using world::EntityId;
using world::Scene;

namespace {

// A box's twelve triangles, each with points of its own (as a file's hard edges have them).
void add_box(TriangleShape& s, const Vec3& lo, const Vec3& hi) {
    const auto corner = [&](int i) { return Vec3{(i & 1) != 0 ? hi.x : lo.x, (i & 2) != 0 ? hi.y : lo.y, (i & 4) != 0 ? hi.z : lo.z}; };
    constexpr int k_faces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : k_faces) {
        for (const int k : {0, 1, 2, 0, 2, 3}) {
            s.corners.push_back(static_cast<u32>(s.points.size()));
            s.points.push_back(corner(f[k]));
        }
    }
}

// A room 6 m square and 3 m high, walls 0.2 m thick, a doorway 1.2 m wide and 2.1 m high in +z.
TriangleShape room() {
    TriangleShape s;
    add_box(s, {-3.0f, -0.2f, -3.0f}, {3.0f, 0.0f, 3.0f});
    add_box(s, {-3.0f, 3.0f, -3.0f}, {3.0f, 3.2f, 3.0f});
    add_box(s, {-3.0f, 0.0f, -3.0f}, {-2.8f, 3.0f, 3.0f});
    add_box(s, {2.8f, 0.0f, -3.0f}, {3.0f, 3.0f, 3.0f});
    add_box(s, {-2.8f, 0.0f, -3.0f}, {2.8f, 3.0f, -2.8f});
    add_box(s, {-2.8f, 0.0f, 2.8f}, {-0.6f, 3.0f, 3.0f});
    add_box(s, {0.6f, 0.0f, 2.8f}, {2.8f, 3.0f, 3.0f});
    add_box(s, {-0.6f, 2.1f, 2.8f}, {0.6f, 3.0f, 3.0f});
    return s;
}

BodyDesc of(TriangleShape shape, DVec3 at = {}, Quat turned = {}) {
    BodyDesc d;
    d.parts.push_back({std::move(shape), {}, {}, {}});
    d.position = at;
    d.rotation = turned;
    return d;
}

BodyDesc ball(DVec3 at, float radius, Vec3 velocity = {}) {
    BodyDesc d;
    d.parts.push_back({SphereShape{radius}, {}, {}, {}});
    d.motion = Motion::dynamic;
    d.position = at;
    d.linear_velocity = velocity;
    return d;
}

// Shapes by name, handed over when the test says.
struct Made final : MeshShapes {
    explicit Made(PhysicsWorld& world) : physics(world) {}
    struct One {
        PreparedShape still, moving;
        bool there = true;
    };
    PhysicsWorld& physics;
    std::map<std::string, One> all;
    std::vector<std::string> changed;
    std::vector<std::pair<std::string, bool>> asked;
    int waits = 0;

    void add(const std::string& name, TriangleShape shape, bool there = true) {
        One o;
        BodyDesc hull;
        hull.motion = Motion::dynamic;
        hull.parts.push_back({ConvexShape{shape.points, -1.0f}, {}, {}, {}});
        o.moving = physics.prepare(hull);
        o.still = physics.prepare(of(std::move(shape)));
        o.there = there;
        GIANT_CHECK(o.still.valid() && o.moving.valid());
        all[name] = o;
    }
    void arrive(const std::string& name) {
        all[name].there = true;
        changed.push_back(name);
    }
    Found find(const std::string& mesh, world::Collision, bool moves) override {
        asked.push_back({mesh, moves});
        const auto it = all.find(mesh);
        if (it == all.end()) return {};
        if (!it->second.there) return {Found::Is::waiting, {}, 10.0f};
        return {Found::Is::ready, moves ? it->second.moving : it->second.still, 0.0f};
    }
    void take_changed(std::vector<std::string>& out, bool wait) override {
        if (wait) {
            ++waits;
            for (auto& [name, o] : all) {
                if (!o.there) arrive(name);
            }
        }
        out.insert(out.end(), changed.begin(), changed.end());
        changed.clear();
    }
};

Entity mesh(const char* name, DVec3 at, Vec3 scale = {1.0f, 1.0f, 1.0f}, world::BodyKind body = world::BodyKind::fixed) {
    Entity e;
    e.shape = world::Shape::mesh;
    e.mesh = name;
    e.transform.position = at;
    e.transform.scale = scale;
    e.body = body;
    return e;
}

void put(Scene& scene, const Entity& e) {
    if (Entity* at = scene.modify(e.id); at != nullptr) *at = e;
}

void step(PhysicsWorld& physics, ScenePhysics& follow, Scene& scene, int steps) {
    for (int i = 0; i < steps; ++i) {
        const world::SceneChanges c = scene.take_changes();
        follow.sync(scene, c.ids, c.all);
        physics.step(1.0 / 60.0);
        follow.update_poses();
    }
}

} // namespace

GIANT_TEST("mesh shapes: a room of triangles is walked into by its doorway, and by nowhere else") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    const PreparedShape unit = physics.prepare(of(room()));
    GIANT_CHECK(unit.valid());
    if (!(unit.valid())) return;
    // As it is, turned, larger, uneven and mirrored: the same room.
    struct Placed {
        Vec3 scale;
        float yaw;
    };
    for (const Placed& p : {Placed{{1.0f, 1.0f, 1.0f}, 0.0f}, Placed{{1.0f, 1.0f, 1.0f}, 0.7f}, Placed{{4.0f, 4.0f, 4.0f}, 0.0f},
                            Placed{{2.0f, 1.0f, 1.5f}, -1.1f}, Placed{{-1.0f, 1.0f, 1.0f}, 0.4f}}) {
        const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, p.yaw);
        const DVec3 at{1000.0, 50.0, -2000.0};
        BodyDesc d;
        d.parts.push_back({BoxShape{}, {}, {}, physics.scaled(unit, p.scale)});
        d.position = at;
        d.rotation = turn;
        const BodyId id = physics.add(d);
        GIANT_CHECK(id != k_no_body);
    if (!(id != k_no_body)) return;
        const auto world_of = [&](Vec3 v) {
            const Vec3 r = rotate(turn, Vec3{v.x * p.scale.x, v.y * p.scale.y, v.z * p.scale.z});
            return at + DVec3{r.x, r.y, r.z};
        };
        // From outside to its middle, all round and at two heights: a ray comes in at the doorway only.
        int in = 0;
        for (int k = 0; k < 360; ++k) {
            const float a = static_cast<float>(k) * 3.14159265f / 180.0f;
            for (const float y : {1.0f, 2.5f}) {
                const DVec3 from = world_of({12.0f * std::sin(a), y, 12.0f * std::cos(a)}), to = world_of({0.0f, y, 0.0f});
                const DVec3 way = to - from;
                const double far_off = std::sqrt(way.x * way.x + way.y * way.y + way.z * way.z);
                const std::optional<RayHit> hit = physics.raycast(from, Vec3{static_cast<float>(way.x / far_off), static_cast<float>(way.y / far_off), static_cast<float>(way.z / far_off)}, static_cast<float>(far_off));
                const bool door = y < 2.1f && std::fabs(std::tan(a)) < 0.6f / 3.0f && std::cos(a) > 0.0f;
                if (!hit) ++in;
                if (!hit != door && std::fabs(std::fabs(std::tan(a)) - 0.2f) > 0.02f) GIANT_CHECK(!hit == door);
            }
        }
        GIANT_CHECK(in >= 20 && in <= 24);
        physics.remove(id);
    }
    // A person goes in at the door and is stopped by the wall.
    const BodyId id = physics.add(of(room()));
    TriangleShape yard;
    add_box(yard, {-20.0f, -1.0f, 3.0f}, {20.0f, 0.0f, 20.0f});
    physics.add(of(yard));
    CharacterDesc who;
    for (const float x : {0.0f, 1.7f}) {
        who.position = {static_cast<double>(x), 0.01, 6.0};
        const CharacterId c = physics.add_character(who);
        for (int k = 0; k < 240; ++k) {
            CharacterInput input;
            input.velocity = {0.0f, 0.0f, k < 180 ? -2.0f : 0.0f};
            physics.set_character_input(c, input);
            physics.step(1.0 / 60.0);
        }
        const std::optional<CharacterState> s = physics.character_state(c);
        GIANT_CHECK(s.has_value());
    if (!(s.has_value())) return;
        // (In at the door, standing on its floor; or outside, before the wall.)
        if (x == 0.0f) GIANT_CHECK(s->position.z < 2.5 && s->position.z > -2.8 && std::fabs(s->position.y) < 0.05);
        else GIANT_CHECK(s->position.z > 3.0);
        physics.remove_character(c);
    }
    physics.remove(id);
}

GIANT_TEST("mesh shapes: a sheet is solid from both sides, a closed mesh lets out what is in it") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    TriangleShape sheet;
    sheet.points = {{-5.0f, 0.0f, -5.0f}, {-5.0f, 0.0f, 5.0f}, {5.0f, 0.0f, 5.0f}, {5.0f, 0.0f, -5.0f}};
    sheet.corners = {0, 1, 2, 0, 2, 3}; // (facing up)
    TriangleShape turned = sheet;
    for (usize t = 0; t < turned.corners.size(); t += 3) std::swap(turned.corners[t + 1], turned.corners[t + 2]);
    physics.add(of(sheet));
    physics.add(of(turned, {20.0, 0.0, 0.0}));
    TriangleShape one = turned;
    one.both_sides = false;
    physics.add(of(one, {40.0, 0.0, 0.0}));
    TriangleShape box;
    add_box(box, {-2.0f, -2.0f, -2.0f}, {2.0f, 2.0f, 2.0f});
    physics.add(of(box, {60.0, 0.0, 0.0}));
    std::vector<BodyId> balls;
    for (const double x : {0.0, 20.0, 40.0, 60.0}) balls.push_back(physics.add(ball({x, x == 60.0 ? 0.0 : 2.0, 0.0}, 0.3f)));
    for (int k = 0; k < 120; ++k) physics.step(1.0 / 60.0);
    GIANT_CHECK_NEAR(physics.state(balls[0])->position.y, 0.3, 0.05);
    GIANT_CHECK_NEAR(physics.state(balls[1])->position.y, 0.3, 0.05);
    GIANT_CHECK(physics.state(balls[2])->position.y < -1.0);
    GIANT_CHECK(physics.state(balls[3])->position.y < -3.0);
}

GIANT_TEST("mesh shapes: a ball rolls over many triangles, or the ground's, as over one floor, whatever their points") {
    JobSystem jobs(2);
    std::mt19937 rng(7);
    TriangleShape floor;
    constexpr int k_n = 60;
    // (Every triangle with points of its own: as a file with a normal a face.)
    for (int j = 0; j < k_n; ++j) {
        for (int i = 0; i < k_n; ++i) {
            const auto p = [&](int a, int b) { return Vec3{static_cast<float>(a) * 0.5f, 0.0f, static_cast<float>(b) * 0.5f}; };
            for (const Vec3& q : {p(i, j), p(i, j + 1), p(i + 1, j + 1), p(i, j), p(i + 1, j + 1), p(i + 1, j)}) {
                floor.corners.push_back(static_cast<u32>(floor.points.size()));
                floor.points.push_back(q);
            }
        }
    }
    HeightShape ground;
    ground.samples = k_n + 1;
    ground.spacing = 0.5f;
    ground.heights.assign(usize{k_n + 1} * (k_n + 1), 0.0f);
    for (const Shape& shape : {Shape{floor}, Shape{ground}}) {
        PhysicsWorld physics(jobs);
        BodyDesc under;
        under.parts.push_back({shape, {}, {}, {}});
        physics.add(under);
        std::vector<BodyId> balls;
        for (int k = 0; k < 40; ++k) {
            const float a = std::uniform_real_distribution<float>(0.2f, 1.3f)(rng);
            BodyDesc d = ball({2.0 + 0.1 * k, 0.25, 2.0}, 0.25f, {6.0f * std::cos(a), 0.0f, 6.0f * std::sin(a)});
            d.angular_damping = 0.0f;
            physics.step(1.0 / 60.0);
            balls.assign(1, physics.add(d));
            float highest = 0.0f, side = 0.0f;
            for (int s = 0; s < 90; ++s) {
                physics.step(1.0 / 60.0);
                const BodyState b = *physics.state(balls[0]);
                highest = std::max(highest, static_cast<float>(b.position.y));
                side = std::max(side, std::fabs(b.linear_velocity.x * std::sin(a) - b.linear_velocity.z * std::cos(a)));
            }
            GIANT_CHECK(highest < 0.255f && side < 0.02f);
            physics.remove(balls[0]);
        }
        // Crates slide over them too: none thrown up at a seam.
        float highest = 0.0f, shortest = 100.0f;
        for (int k = 0; k < 40; ++k) {
            const float a = std::uniform_real_distribution<float>(0.2f, 1.3f)(rng);
            BodyDesc d;
            d.motion = Motion::dynamic;
            d.friction = 0.2f;
            d.parts.push_back({BoxShape{{0.3f, 0.25f, 0.2f}}, {}, {}, {}});
            d.position = {2.0 + 0.1 * k, 0.25, 2.0};
            d.linear_velocity = {6.0f * std::cos(a), 0.0f, 6.0f * std::sin(a)};
            const BodyId id = physics.add(d);
            for (int s = 0; s < 90; ++s) {
                physics.step(1.0 / 60.0);
                highest = std::max(highest, static_cast<float>(physics.state(id)->position.y));
            }
            const DVec3 to = physics.state(id)->position - d.position;
            shortest = std::min(shortest, static_cast<float>(std::hypot(to.x, to.z)));
            physics.remove(id);
        }
        GIANT_CHECK(highest < 0.255f && shortest > 4.5f);
    }
}

GIANT_TEST("mesh shapes: what is no mesh is refused, what does not move does not fall") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    TriangleShape s;
    GIANT_CHECK(!physics.prepare(of(s)).valid());
    s.points = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    GIANT_CHECK(!physics.prepare(of(s)).valid()); // (no corners)
    s.corners = {0, 1, 7};
    GIANT_CHECK(!physics.prepare(of(s)).valid());
    s.corners = {0, 1, 1, 0, 0, 0};
    GIANT_CHECK(!physics.prepare(of(s)).valid());
    s.corners = {0, 2, 1, 0}; // (a corner over: left out)
    GIANT_CHECK(physics.prepare(of(s)).valid());
    BodyDesc falls = of(s);
    falls.motion = Motion::dynamic;
    GIANT_CHECK(physics.add(falls) == k_no_body);
    BodyDesc ready;
    ready.parts.push_back({BoxShape{}, {}, {}, physics.scaled(physics.prepare(of(s)), {2.0f, 2.0f, 2.0f})});
    ready.motion = Motion::dynamic;
    GIANT_CHECK(physics.add(ready) == k_no_body);
    s.points[1].x = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!physics.prepare(of(s)).valid());
    GIANT_CHECK(physics.size() == 0);
}

GIANT_TEST("mesh entities: they collide by the shape given, once it is there, and nothing falls through before") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape slab;
    add_box(slab, {-5.0f, -0.5f, -5.0f}, {5.0f, 0.0f, 5.0f});
    made.add("floor.glb", slab, false);
    TriangleShape block;
    add_box(block, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    made.add("block.glb", block);
    follow.set_mesh_shapes(&made);
    const EntityId floor = scene.add(mesh("floor.glb", {0.0, 0.0, 0.0}));
    const EntityId nothing = scene.add(mesh("grass.glb", {0.0, 0.0, 0.0}));
    const EntityId decor = scene.add(mesh("block.glb", {0.0, 1.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::none));
    const EntityId crate = scene.add(mesh("block.glb", {0.0, 2.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::dynamic));
    const EntityId away = scene.add(mesh("block.glb", {500.0, 2.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::dynamic));
    step(physics, follow, scene, 30);
    GIANT_CHECK(follow.stats().meshes_waiting == 1 && follow.stats().not_colliding >= 2);
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {3.0, 0.0, 3.0}) && !follow.ground_waiting(scene.terrain, {500.0, 0.0, 0.0}));
    GIANT_CHECK(follow.body_of(crate) == k_no_body && follow.body_of(away) != k_no_body); // (one over the floor waits for it)
    made.arrive("floor.glb");
    step(physics, follow, scene, 120);
    GIANT_CHECK(follow.stats().meshes_waiting == 0 && follow.body_of(floor) != k_no_body && follow.body_of(nothing) == k_no_body &&
                follow.body_of(decor) == k_no_body);
    GIANT_CHECK(follow.poses().contains(crate));
    if (!(follow.poses().contains(crate))) return;
    GIANT_CHECK_NEAR(follow.poses().at(crate).position.y, 0.5, 0.05);
    GIANT_CHECK(std::find(made.asked.begin(), made.asked.end(), std::pair<std::string, bool>{"block.glb", true}) != made.asked.end());
    GIANT_CHECK(std::find(made.asked.begin(), made.asked.end(), std::pair<std::string, bool>{"floor.glb", true}) == made.asked.end());
    // A colour changes nothing; another way to collide, another mesh, another size: made again.
    const BodyId was = follow.body_of(floor);
    Entity e = *scene.find(floor);
    e.material.roughness = 0.1f;
    put(scene, e);
    step(physics, follow, scene, 1);
    GIANT_CHECK(follow.body_of(floor) == was);
    e.collision = world::Collision::box;
    put(scene, e);
    step(physics, follow, scene, 1);
    GIANT_CHECK(follow.body_of(floor) != was && follow.body_of(floor) != k_no_body);
    // Read again with another shape: the body follows, and what stood on it is not left in the air.
    TriangleShape low;
    add_box(low, {-5.0f, -2.5f, -5.0f}, {5.0f, -2.0f, 5.0f});
    made.add("floor.glb", low);
    made.changed.push_back("floor.glb");
    step(physics, follow, scene, 120);
    GIANT_CHECK_NEAR(follow.poses().at(crate).position.y, -1.5, 0.05);
    // Gone from the disk, then from the scene.
    made.all.erase("floor.glb");
    made.changed.push_back("floor.glb");
    step(physics, follow, scene, 1);
    GIANT_CHECK(follow.body_of(floor) == k_no_body);
    for (const EntityId id : {floor, nothing, decor, crate, away}) scene.remove(id);
    step(physics, follow, scene, 1);
    GIANT_CHECK(physics.size() == 0);
}

GIANT_TEST("mesh entities: flush waits for their shapes; a kit's mesh pieces stand too; none given, none collide") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    made.add("room.glb", room(), false);
    world::Kit kit{"house", {}};
    kit.pieces.push_back({});
    kit.pieces.back().shape = world::Shape::mesh;
    kit.pieces.back().mesh = "room.glb";
    kit.pieces.back().transform.position = {0.0, 1.0, 0.0};
    scene.kits.push_back(kit);
    Entity e;
    e.shape = world::Shape::kit;
    e.kit = "house";
    e.transform.position = {100.0, 0.0, 0.0};
    e.transform.scale = {2.0f, 2.0f, 2.0f};
    const EntityId house = scene.add(e);
    const EntityId one = scene.add(mesh("room.glb", {0.0, 0.0, 0.0}));
    const EntityId drops = scene.add(mesh("room.glb", {0.0, 30.0, 0.0}, {0.1f, 0.1f, 0.1f}, world::BodyKind::dynamic));
    follow.flush(scene, {}, true);
    GIANT_CHECK(physics.size() == 0);
    follow.set_mesh_shapes(&made);
    follow.flush(scene);
    GIANT_CHECK(physics.size() == 3 && follow.body_of(house) != k_no_body && follow.body_of(one) != k_no_body && follow.body_of(drops) != k_no_body);
    // The house's floor: its piece at 1 m, twice as large, so at 2 m.
    const std::optional<RayHit> hit = physics.raycast({100.0, 4.0, 0.0}, {0.0f, -1.0f, 0.0f}, 50.0f);
    GIANT_CHECK(hit.has_value());
    if (!(hit.has_value())) return;
    GIANT_CHECK_NEAR(hit->point.y, 2.0, 1e-3);
    follow.set_mesh_shapes(nullptr);
    follow.flush(scene);
    GIANT_CHECK(physics.size() == 0);
}

GIANT_TEST("mesh entities: while another shape of theirs is made they keep the one they have, and what stands on them stands") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape slab;
    add_box(slab, {-5.0f, -0.5f, -5.0f}, {5.0f, 0.0f, 5.0f});
    made.add("floor.glb", slab);
    follow.set_mesh_shapes(&made);
    const EntityId floor = scene.add(mesh("floor.glb", {0.0, 0.0, 0.0}));
    step(physics, follow, scene, 1);
    const CharacterId one = physics.add_character({.position = {1.0, 0.05, 0.0}});
    step(physics, follow, scene, 30);
    const BodyId was = follow.body_of(floor);
    GIANT_CHECK(was != k_no_body && physics.character_state(one)->on_ground);
    // It is to be driven (a lift in a cutscene), its hulls not made yet; then it is put 2 m along, as it is.
    made.all["floor.glb"].there = false;
    follow.set_driven(scene, std::span<const EntityId>(&floor, 1));
    double lowest = 1.0;
    for (int k = 0; k < 60; ++k) {
        if (k == 30) {
            Entity e = *scene.find(floor);
            e.transform.position.x = 2.0;
            put(scene, e);
        }
        step(physics, follow, scene, 1);
        lowest = std::min(lowest, physics.character_state(one)->position.y);
    }
    GIANT_CHECK(follow.body_of(floor) == was);
    GIANT_CHECK_NEAR(physics.state(was)->position.x, 2.0, 1e-6);
    made.arrive("floor.glb");
    step(physics, follow, scene, 2);
    const BodyId now = follow.body_of(floor);
    GIANT_CHECK(now != was && now != k_no_body && !physics.state(was).has_value());
    for (int k = 0; k < 120; ++k) {
        world::Transform to = scene.find(floor)->transform;
        to.position.y = 0.01 * k;
        GIANT_CHECK(follow.drive(floor, to, false));
        step(physics, follow, scene, 1);
        lowest = std::min(lowest, physics.character_state(one)->position.y);
    }
    GIANT_CHECK(lowest > -0.05);
    GIANT_CHECK_NEAR(physics.character_state(one)->position.y, 1.19, 0.06);
    GIANT_CHECK(physics.character_state(one)->on_ground);
    // Its file read again meanwhile, then gone: nothing under one's feet only then.
    follow.set_driven(scene, {});
    step(physics, follow, scene, 90);
    made.all["floor.glb"].there = false;
    made.changed.push_back("floor.glb");
    step(physics, follow, scene, 30);
    GIANT_CHECK(follow.body_of(floor) != k_no_body && physics.character_state(one)->on_ground);
    made.all.erase("floor.glb");
    made.changed.push_back("floor.glb");
    step(physics, follow, scene, 2);
    GIANT_CHECK(follow.body_of(floor) == k_no_body);
}

GIANT_TEST("mesh entities: what waits for its shape is waited for where it is now, and by flush to the last one") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape slab;
    add_box(slab, {-5.0f, -0.5f, -5.0f}, {5.0f, 0.0f, 5.0f});
    made.add("floor.glb", slab, false);
    TriangleShape block;
    add_box(block, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
    made.add("block.glb", block, false);
    follow.set_mesh_shapes(&made);
    const EntityId floor = scene.add(mesh("floor.glb", {0.0, 0.0, 0.0}));
    step(physics, follow, scene, 1);
    Entity e = *scene.find(floor);
    e.transform.position = {300.0, 0.0, 0.0};
    put(scene, e);
    step(physics, follow, scene, 1);
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {300.0, 0.0, 0.0}) && !follow.ground_waiting(scene.terrain, {0.0, 0.0, 0.0}));
    // One to fall on it, whose own shape is asked for only once the floor is there.
    const EntityId crate = scene.add(mesh("block.glb", {300.0, 2.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::dynamic));
    follow.flush(scene, std::span<const EntityId>(&crate, 1));
    GIANT_CHECK(follow.body_of(floor) != k_no_body && follow.body_of(crate) != k_no_body && follow.stats().meshes_waiting == 0);
}

GIANT_TEST("mesh entities: one that is to be another, larger or elsewhere is waited for; one that fell and is to stand stops") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape block, floor;
    add_box(block, {-1.0f, -1.0f, -1.0f}, {1.0f, 0.0f, 1.0f});
    add_box(floor, {-10.0f, -1.0f, -10.0f}, {10.0f, 0.0f, 10.0f}); // (Made says 10 m of those awaited)
    made.add("block.glb", block);
    made.add("floor.glb", floor, false);
    follow.set_mesh_shapes(&made);
    const EntityId one = scene.add(mesh("block.glb", {0.0, 0.0, 0.0}));
    step(physics, follow, scene, 2);
    const BodyId was = follow.body_of(one);
    Entity e = *scene.find(one);
    e.mesh = "floor.glb";
    e.transform.position.x = 200.0;
    put(scene, e);
    const EntityId crate = scene.add(mesh("block.glb", {206.0, 3.0, 0.0}, {0.5f, 0.5f, 0.5f}, world::BodyKind::dynamic));
    step(physics, follow, scene, 60);
    GIANT_CHECK(follow.body_of(one) == was && follow.body_of(crate) == k_no_body);
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {206.0, 0.0, 0.0}) && !follow.ground_waiting(scene.terrain, {0.0, 0.0, 0.0}));
    made.arrive("floor.glb");
    step(physics, follow, scene, 120);
    GIANT_CHECK(!follow.ground_waiting(scene.terrain, {206.0, 0.0, 0.0}) && follow.poses().contains(crate));
    if (!follow.poses().contains(crate)) return;
    GIANT_CHECK_NEAR(follow.poses().at(crate).position.y, 0.5, 0.05);
    // Two driven side by side, their shapes awaited: neither waits for the other.
    made.all["block.glb"].there = false;
    const EntityId a = scene.add(mesh("block.glb", {500.0, 3.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::dynamic));
    const EntityId b = scene.add(mesh("block.glb", {502.0, 3.0, 0.0}, {1.0f, 1.0f, 1.0f}, world::BodyKind::dynamic));
    const EntityId both[] = {a, b};
    follow.set_driven(scene, both);
    step(physics, follow, scene, 5);
    e = *scene.find(a);
    e.material.roughness = 0.1f;
    put(scene, e);
    step(physics, follow, scene, 5);
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {500.0, 0.0, 0.0}));
    made.arrive("block.glb");
    step(physics, follow, scene, 3);
    GIANT_CHECK(follow.body_of(a) != k_no_body && follow.body_of(b) != k_no_body);
    // Falling, then to stand, its triangles not made yet.
    follow.set_driven(scene, {});
    step(physics, follow, scene, 10);
    made.all["block.glb"].there = false;
    e = *scene.find(a);
    e.body = world::BodyKind::fixed;
    put(scene, e);
    step(physics, follow, scene, 30);
    GIANT_CHECK(!follow.poses().contains(a) || follow.poses().at(a).position == scene.find(a)->transform.position);
    made.arrive("block.glb");
    step(physics, follow, scene, 3);
    GIANT_CHECK(follow.body_of(a) != k_no_body);
    GIANT_CHECK_NEAR(physics.state(follow.body_of(a))->position.y, 3.0, 1e-6);
}

GIANT_TEST("mesh entities: many come, go and are read again at random; each has its body in the end, and only that") {
    JobSystem jobs(2);
    PhysicsWorld physics(jobs);
    for (u32 seed = 0; seed < 12; ++seed) {
        Made made(physics);
        std::mt19937 rng(seed);
        const auto pick = [&](u32 n) { return static_cast<u32>(rng() % n); };
        ScenePhysics follow(physics);
        Scene scene;
        TriangleShape block;
        add_box(block, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f});
        const std::array<std::string, 4> names{"a.glb", "b.glb", "c.glb", "d.glb"};
        for (const std::string& n : names) made.add(n, block, pick(2) != 0);
        follow.set_mesh_shapes(&made);
        std::vector<EntityId> ids;
        const auto random_entity = [&] {
            Entity e = mesh(names[pick(4)].c_str(), {static_cast<double>(pick(60)), static_cast<double>(pick(30)), static_cast<double>(pick(60))});
            e.body = static_cast<world::BodyKind>(pick(3));
            e.collision = static_cast<world::Collision>(pick(5));
            if (pick(5) == 0) e.shape = world::Shape::cube;
            const float s = 0.2f + 0.3f * static_cast<float>(pick(8));
            e.transform.scale = {s, pick(2) != 0 ? s : -s, s};
            return e;
        };
        for (int k = 0; k < 400; ++k) {
            const u32 what = pick(10);
            if (what < 4 || ids.empty()) {
                ids.push_back(scene.add(random_entity()));
            } else if (what < 6) {
                Entity e = random_entity();
                e.id = ids[pick(static_cast<u32>(ids.size()))];
                put(scene, e);
            } else if (what < 7) {
                const u32 at = pick(static_cast<u32>(ids.size()));
                scene.remove(ids[at]);
                ids.erase(ids.begin() + at);
            } else if (what == 7) {
                made.all[names[pick(4)]].there = false; // (being read again)
            } else if (what == 8) {
                made.arrive(names[pick(4)]);
            } else {
                follow.set_driven(scene, pick(2) != 0 ? std::span<const EntityId>(&ids[pick(static_cast<u32>(ids.size()))], 1) : std::span<const EntityId>());
            }
            step(physics, follow, scene, 1);
        }
        for (const std::string& n : names) made.arrive(n);
        follow.set_driven(scene, {});
        step(physics, follow, scene, 3);
        usize wanted = 0;
        for (const Entity& e : scene.entities()) {
            const bool collides = e.body != world::BodyKind::none;
            wanted += collides ? 1u : 0u;
            GIANT_CHECK((follow.body_of(e.id) != k_no_body) == collides);
        }
        GIANT_CHECK(physics.size() == wanted);
        GIANT_CHECK(follow.stats().meshes_waiting == 0 && follow.stats().refused == 0);
        GIANT_CHECK(!follow.ground_waiting(scene.terrain, {30.0, 0.0, 30.0}));
        follow.clear();
        GIANT_CHECK(physics.size() == 0);
    }
}

GIANT_TEST("mesh shapes: what falls as sheets with no thickness has a weight, is pushed as light things are, and comes to rest") {
    JobSystem jobs(1);
    for (const int sheets : {1, 6}) {
        PhysicsWorld physics(jobs);
        BodyDesc ground;
        ground.parts.push_back({BoxShape{{50.0f, 1.0f, 50.0f}}, {}, {}, {}});
        ground.position = {0.0, -1.0, 0.0};
        physics.add(ground);
        BodyDesc raft;
        raft.motion = Motion::dynamic;
        raft.position = {0.0, 1.0, 0.0};
        for (int k = 0; k < sheets; ++k) {
            const float x = 0.5f * static_cast<float>(k);
            raft.parts.push_back({ConvexShape{{{x, 0.0f, -1.0f}, {x, 0.0f, 1.0f}, {x + 0.4f, 0.0f, 1.0f}, {x + 0.4f, 0.0f, -1.0f}}, 0.0f}, {}, {}, {}});
        }
        const BodyId id = physics.add(raft);
        GIANT_CHECK(id != k_no_body);
        physics.add(ball({0.2, 4.0, 0.0}, 0.2f, {1.0f, -3.0f, 0.0f}));
        float fastest = 0.0f;
        for (int k = 0; k < 900; ++k) {
            physics.step(1.0 / 60.0);
            fastest = std::max(fastest, length(physics.state(id)->linear_velocity));
        }
        const BodyState s = *physics.state(id);
        GIANT_CHECK(fastest < 15.0f && length(s.linear_velocity) < 0.1f && s.position.y > -0.05 && s.position.y < 0.5 && std::fabs(s.position.x) < 10.0);
    }
}

GIANT_TEST("mesh shapes: a place is found by any point it holds, and by no other, whatever its size and wherever it was") {
    std::mt19937 rng(3);
    const auto to = [&](double most) { return std::uniform_real_distribution<double>(-most, most)(rng); };
    PlaceGrid grid;
    std::map<u64, std::pair<DVec3, double>> all;
    int held = 0;
    for (int k = 0; k < 20000; ++k) {
        const u64 id = rng() % 60;
        const DVec3 at{to(300.0), to(50.0), to(300.0)};
        if (rng() % 3 == 0) {
            grid.drop(id);
            all.erase(id);
        } else {
            const double reach = rng() % 40 == 0 ? 3e5 : std::pow(10.0, 0.5 + 0.5 * to(1.0)) * (rng() % 9 == 0 ? 20.0 : 1.0);
            const DVec3 where = rng() % 2 == 0 && all.contains(id) ? all[id].first + DVec3{to(1.0), 0.0, to(1.0)} : at;
            grid.put(id, where, reach);
            all[id] = {where, reach};
        }
        const DVec3 p{to(400.0), to(50.0), to(400.0)};
        const bool in = std::any_of(all.begin(), all.end(), [&](const auto& a) { return std::hypot(p.x - a.second.first.x, p.z - a.second.first.z) <= a.second.second; });
        held += in ? 1 : 0;
        GIANT_CHECK(grid.any(p) == in && grid.size() == all.size());
    }
    GIANT_CHECK(held > 1000 && held < 19000);
    grid.clear();
    GIANT_CHECK(grid.size() == 0 && !grid.any({}));
}

GIANT_TEST("mesh shapes: what falls is held for a kit's floor on its way, whatever the kit's body says") {
    for (const world::BodyKind body : {world::BodyKind::fixed, world::BodyKind::dynamic}) {
        JobSystem jobs(1);
        PhysicsWorld physics(jobs);
        Made made(physics);
        ScenePhysics follow(physics);
        Scene scene;
        TriangleShape block, floor;
        add_box(block, {-1.0f, -1.0f, -1.0f}, {1.0f, 0.0f, 1.0f});
        add_box(floor, {-10.0f, -1.0f, -10.0f}, {10.0f, 0.0f, 10.0f});
        made.add("block", block, false);
        made.add("floor", floor, false);
        follow.set_mesh_shapes(&made);
        world::Kit kit{"k", {}};
        for (const char* name : {"block", "floor"}) {
            world::KitPiece piece;
            piece.shape = world::Shape::mesh;
            piece.mesh = name;
            kit.pieces.push_back(piece);
        }
        scene.kits.push_back(kit);
        Entity e;
        e.shape = world::Shape::kit;
        e.kit = "k";
        e.body = body;
        scene.add(e);
        step(physics, follow, scene, 2);
        made.arrive("block");
        step(physics, follow, scene, 2);
        made.changed.push_back("block"); // (its file read once more)
        step(physics, follow, scene, 2);
        const EntityId crate = scene.add(mesh("block", {6.0, 3.0, 0.0}, {0.3f, 0.3f, 0.3f}, world::BodyKind::dynamic));
        step(physics, follow, scene, 100);
        made.arrive("floor");
        step(physics, follow, scene, 120);
        const auto pose = follow.poses().find(crate);
        GIANT_CHECK(pose != follow.poses().end() && pose->second.position.y > 0.0 && pose->second.position.y < 0.5);
    }
}

GIANT_TEST("mesh shapes: one let go by a cutscene stands at home while its triangles are made; one driven is waited for where it is") {
    JobSystem jobs(1);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape floor;
    add_box(floor, {-10.0f, -1.0f, -10.0f}, {10.0f, 0.0f, 10.0f});
    made.add("floor", floor);
    made.add("far floor", floor, false);
    follow.set_mesh_shapes(&made);
    const EntityId lift = scene.add(mesh("floor", {})), ferry = scene.add(mesh("far floor", {100.0, 0.0, 0.0}));
    const EntityId both[] = {lift, ferry};
    step(physics, follow, scene, 1);
    follow.set_driven(scene, both);
    const auto drive = [&](int steps) {
        for (int k = 0; k < steps; ++k) {
            world::Transform to = scene.find(lift)->transform;
            to.position = {0.0, 5.0, 0.0};
            to.scale = {2.0f, 1.0f, 2.0f};
            follow.drive(lift, to, false);
            to.position = {300.0, 0.0, 0.0};
            to.scale = {1.0f, 1.0f, 1.0f};
            follow.drive(ferry, to, false);
            step(physics, follow, scene, 1);
        }
    };
    drive(30);
    GIANT_CHECK_NEAR(physics.state(follow.body_of(lift))->position.y, 5.0, 0.01);
    GIANT_CHECK(follow.ground_waiting(scene.terrain, {300.0, 0.0, 0.0}) && !follow.ground_waiting(scene.terrain, {100.0, 0.0, 0.0}));
    Entity crate;
    crate.body = world::BodyKind::dynamic;
    crate.transform.position = {303.0, 2.0, 0.0};
    const EntityId on = scene.add(crate);
    drive(60);
    made.arrive("far floor");
    drive(90);
    GIANT_CHECK(follow.poses().contains(on) && std::fabs(follow.poses().at(on).position.y - 0.5) < 0.05);
    made.all["floor"].there = false;
    follow.set_driven(scene, {});
    step(physics, follow, scene, 10);
    GIANT_CHECK_NEAR(physics.state(follow.body_of(lift))->position.y, 0.0, 1e-6);
    // (At its own size again: nothing 15 m out, where it was drawn twice as wide.)
    GIANT_CHECK(physics.raycast({5.0, 3.0, 0.0}, {0.0f, -1.0f, 0.0f}, 5.0f).has_value() && !physics.raycast({15.0, 3.0, 0.0}, {0.0f, -1.0f, 0.0f}, 5.0f).has_value());
    made.arrive("floor");
    step(physics, follow, scene, 5);
    GIANT_CHECK_NEAR(physics.state(follow.body_of(lift))->position.y, 0.0, 1e-6);
}

GIANT_TEST("mesh shapes stress: thousands held back while thousands of meshes are on their way cost next to nothing") {
    JobSystem jobs(1);
    PhysicsWorld physics(jobs);
    Made made(physics);
    ScenePhysics follow(physics);
    Scene scene;
    TriangleShape rock;
    add_box(rock, {-1.0f, -1.0f, -1.0f}, {1.0f, 0.0f, 1.0f});
    made.add("rock", rock, false);
    follow.set_mesh_shapes(&made);
    std::mt19937 rng(1);
    std::uniform_real_distribution<double> along(0.0, 2000.0);
#ifdef NDEBUG
    constexpr int k_rocks = 10000, k_crates = 2000;
#else
    constexpr int k_rocks = 1000, k_crates = 200;
#endif
    for (int k = 0; k < k_rocks; ++k) scene.add(mesh("rock", {along(rng), 0.0, along(rng)}, {0.2f, 0.2f, 0.2f}));
    for (int k = 0; k < k_crates; ++k) {
        Entity e;
        e.body = world::BodyKind::dynamic;
        e.transform.position = {along(rng), 5.0, along(rng)};
        scene.add(e);
    }
    std::vector<double> took;
    for (int k = 0; k < 80; ++k) {
        const world::SceneChanges c = scene.take_changes();
        const auto from = std::chrono::steady_clock::now();
        follow.sync(scene, c.ids, c.all);
        if (k >= 40) took.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
    }
    std::sort(took.begin(), took.end());
    int held = 0;
    for (const Entity& e : scene.entities()) held += e.body == world::BodyKind::dynamic && follow.body_of(e.id) == k_no_body ? 1 : 0;
    std::printf("    %d held back by %d on their way: %.3f ms a frame\n", held, k_rocks, took[took.size() / 2]);
    GIANT_CHECK(held > 0 && took[took.size() / 2] < 4.0);
}
