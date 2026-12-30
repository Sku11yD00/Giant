// The marks blows leave (DamageMarks): what each material shows, where, how big; a mark going with
// its thing as it moves, comes loose or breaks into the pieces cut from it; a storm of blows.
#include "../src/damage_marks.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include <array>
#include <cmath>
#include <optional>
#include <random>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    Json marks() { return run("get_physics").value["marks"]; }
    std::vector<render::Decal> decals(const DVec3& camera = {0.0, 2.0, 0.0}) {
        std::vector<render::Decal> out;
        physics.marks().decals(state.scene, physics.bodies(), camera, 0.001f, out);
        return out;
    }
    bool strike(world::EntityId id, std::optional<u32> piece, const DVec3& at, const Vec3& out, float blow) {
        return physics.marks().add(state.scene, physics.bodies(), {id, piece, at, out, blow, false});
    }
};

double apart(const DVec3& a, const DVec3& b) {
    const DVec3 d = a - b;
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}
Vec3 up_of(const render::Decal& d) { return rotate(d.rotation, {0.0f, 1.0f, 0.0f}); }

} // namespace

GIANT_TEST("damage marks: what falls marks what it lands on, by its material, facing out; gone on stopping") {
    const struct {
        const char* surface;
        const char* kind; // null: none
    } cases[] = {{"concrete", "cracks"}, {"stone", "cracks"}, {"brick", "cracks"}, {"plaster", "cracks"}, {"drywall", "cracks"},
                 {"metal", "dent"},      {"glass", "web"},    {"wood", "gouge"},   {"flesh", nullptr},    {"dirt", nullptr},
                 {"foliage", nullptr}};
    for (const auto& c : cases) {
        Fixture f;
        f.state.scene.destruction.glass_shatters = false; // (the slab of glass is to be marked, not to shatter under the ball)
        const world::EntityId slab = f.create({{"shape", "cube"}, {"position", {0, 0.5, 0}}, {"scale", {6, 1, 6}}, {"surface", c.surface}});
        f.create({{"shape", "sphere"}, {"position", {0.5, 4, 0.25}}, {"scale", {0.6, 0.6, 0.6}}, {"body", "dynamic"}, {"surface", "dirt"}});
        GIANT_CHECK(f.marks()["count"] == 0);
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 1.2}}).ok);
        const Json m = f.marks();
        if (c.kind == nullptr) {
            GIANT_CHECK(m["count"] == 0 && f.decals().empty());
            continue;
        }
        GIANT_CHECK(m["count"].get<u32>() >= 1 && m[c.kind] == m["count"]);
        GIANT_CHECK(f.physics.marks().marks().count(slab) == 1 && f.physics.marks().marks().size() == 1);
        const std::vector<render::Decal> d = f.decals();
        GIANT_CHECK(!d.empty());
        if (!d.empty()) {
            GIANT_CHECK(apart(d[0].position, {0.5, 1.0, 0.25}) < 0.1 && up_of(d[0]).y > 0.98f);
            GIANT_CHECK(d[0].size.x > 0.05f && d[0].size.x < 3.0f && d[0].size.y <= d[0].size.x + 0.06f);
        }
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.marks()["count"] == 0 && f.decals().empty());
    }
}

GIANT_TEST("damage marks: a harder blow marks wider, a blow on a mark deepens it, a tap leaves none") {
    Fixture f;
    const world::EntityId wall = f.create({{"shape", "cube"}, {"position", {0, 2, 0}}, {"scale", {20, 4, 0.4}}, {"surface", "concrete"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    DamageMarks& marks = f.physics.marks();
    marks.begin_frame();
    const Vec3 out{0.0f, 0.0f, 1.0f};
    GIANT_CHECK(!f.strike(wall, std::nullopt, {-8, 2, 0.2}, out, 20.0f));
    GIANT_CHECK(f.strike(wall, std::nullopt, {-8, 2, 0.2}, out, 200.0f));
    GIANT_CHECK(f.strike(wall, std::nullopt, {5, 2, 0.2}, out, 20000.0f));
    GIANT_CHECK(marks.size() == 2);
    const auto& list = marks.marks().at(wall);
    const float light = list[0].size, hard = list[1].size;
    GIANT_CHECK(hard > 4.0f * light && hard < 5.0f * light); // (a cube root)
    // The same place struck fifty times: one mark, wider and deeper, never past half as wide again.
    const float depth = list[0].depth;
    for (int i = 0; i < 50; ++i) GIANT_CHECK(f.strike(wall, std::nullopt, {-8, 2, 0.2}, out, 200.0f));
    GIANT_CHECK(marks.size() == 2 && marks.marks().at(wall)[0].hits == 51);
    GIANT_CHECK(marks.marks().at(wall)[0].size > light && marks.marks().at(wall)[0].size <= 1.501f * light);
    GIANT_CHECK(marks.marks().at(wall)[0].depth > depth);
    // The other side of the wall there is another mark; numbers that are none are refused.
    GIANT_CHECK(f.strike(wall, std::nullopt, {-8, 2, -0.2}, {0.0f, 0.0f, -1.0f}, 200.0f) && marks.size() == 3);
    const float nan = std::nanf("");
    GIANT_CHECK(!f.strike(wall, std::nullopt, {0, 2, 0.2}, {nan, 0.0f, 1.0f}, 200.0f));
    GIANT_CHECK(!f.strike(wall, std::nullopt, {0, 2, 0.2}, out, nan) && !f.strike(wall, std::nullopt, {0, 2, 0.2}, {}, 200.0f));
    GIANT_CHECK(!f.strike(9999, std::nullopt, {0, 2, 0.2}, out, 200.0f));
    // Off, cleared, held to `most`.
    GIANT_CHECK(f.run("set_damage_marks", {{"most", 2}}).value["count"] == 2 && marks.marks().at(wall)[0].size > 1.0f);
    GIANT_CHECK(f.run("set_damage_marks", {{"clear", true}}).value["count"] == 0);
    GIANT_CHECK(f.run("set_damage_marks", {{"on", false}}).ok && !f.strike(wall, std::nullopt, {0, 2, 0.2}, out, 2000.0f));
    GIANT_CHECK(!f.run("set_damage_marks", {{"most", -1}}).ok && !f.run("set_damage_marks", {{"most", 1000000}}).ok);
}

GIANT_TEST("damage marks: a gouge lies along the grain, whichever way its post is turned") {
    Fixture f;
    const world::EntityId post = f.create({{"shape", "cube"}, {"position", {0, 0, 0}}, {"rotation", {{"pitch", 0}, {"yaw", 35}, {"roll", 90}}}, {"scale", {0.3, 5, 0.3}}, {"surface", "wood"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    const Quat turn = f.state.scene.find(post)->transform.rotation;
    f.physics.marks().begin_frame();
    const Vec3 out = rotate(turn, {0.0f, 0.0f, 1.0f});
    const Vec3 at = out * 0.15f;
    GIANT_CHECK(f.strike(post, std::nullopt, {at.x, at.y, at.z}, out, 500.0f));
    const std::vector<render::Decal> d = f.decals();
    GIANT_CHECK(d.size() == 1);
    if (d.size() == 1) {
        GIANT_CHECK(dot(up_of(d[0]), out) > 0.999f && d[0].size.x > 2.9f * d[0].size.z);
        GIANT_CHECK(std::fabs(dot(rotate(d[0].rotation, {1.0f, 0.0f, 0.0f}), rotate(turn, {0.0f, 1.0f, 0.0f}))) > 0.999f);
    }
}

GIANT_TEST("damage marks: a blast marks the walls round it; a loose piece takes its marks along") {
    Fixture f;
    f.create({{"shape", "cube"}, {"position", {0, -0.5, 0}}, {"scale", {60, 1, 60}}, {"surface", "dirt"}});
    const Json wall = {{"shape", "cube"}, {"position", {0, 2, 0}}, {"scale", {4, 4, 0.4}}, {"surface", "concrete"}};
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", {wall}}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 4000}}).ok);
    const world::EntityId id = f.create({{"kit", "wall"}, {"position", {0, 0, 5}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    // Not enough to break it.
    ai::CommandResult r = f.run("impact", {{"point", {0, 2, 3}}, {"radius", 5}, {"impulse", 3000}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 0);
    const usize made = f.physics.marks().size();
    GIANT_CHECK(made >= 1 && f.marks()["cracks"] == made);
    for (const render::Decal& d : f.decals()) GIANT_CHECK(std::fabs(d.position.z - 4.8) < 0.02 && up_of(d).z < -0.99f);
    // Then broken off: its marks lie in it as it flies.
    r = f.run("impact", {{"point", {0, 2, 3}}, {"radius", 5}, {"impulse", 60000}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 1 && f.physics.marks().size() >= made);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1.5}}).ok);
    const auto& poses = f.physics.piece_poses().at(id);
    GIANT_CHECK(poses.size() == 1 && poses[0].at.position.z > 5.3);
    const std::vector<render::Decal> d = f.decals();
    GIANT_CHECK(d.size() >= 2 * made);
    // (A piece this big may crack where it falls; one smaller, lying loose, does not: a heap is not all stars.)
    static_assert(DamageMarks::k_least_cracked < 4.0f);
    for (const render::Decal& one : d) {
        const DVec3 to = one.position - poses[0].at.position;
        const Vec3 in = rotate(conjugate(poses[0].at.rotation), {static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
        GIANT_CHECK(std::fabs(in.x) < 2.02f && std::fabs(in.y) < 2.02f && std::fabs(in.z) < 0.22f);
    }
}

GIANT_TEST("damage marks: a piece that breaks into the pieces cut from it leaves each mark on the one that had its place") {
    Fixture f;
    world::Kit k;
    k.name = "slab";
    k.breakable = true;
    k.strength = 2000.0f;
    const auto cube = [&](const DVec3& at, const Vec3& size, u32 parent, float yaw) {
        world::KitPiece p;
        p.transform.position = at;
        p.transform.scale = size;
        p.transform.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw);
        p.parent = parent;
        p.level = parent == world::k_no_parent ? 1 : 2;
        p.material.surface = world::Surface::stone;
        k.pieces.push_back(p);
    };
    cube({0, 1, 0}, {8.0f, 2.0f, 2.0f}, world::k_no_parent, 0.0f);
    for (int i = 0; i < 4; ++i) cube({-3.0 + 2.0 * i, 1, 0}, {2.0f, 2.0f, 2.0f}, 0, 1.5707963f * static_cast<float>(i));
    f.state.scene.kits.push_back(k);
    f.create({{"shape", "cube"}, {"position", {0, -0.5, 0}}, {"scale", {80, 1, 80}}, {"surface", "dirt"}});
    const world::EntityId id = f.create({{"kit", "slab"}, {"position", {0, 0, 0}}, {"rotation", {{"pitch", 0}, {"yaw", 90}, {"roll", 0}}}, {"scale", {1.5, 1.5, 1.5}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    f.physics.marks().begin_frame();
    const Quat turn = f.state.scene.find(id)->transform.rotation;
    const Vec3 side = rotate(turn, {0.0f, 0.0f, 1.0f});
    std::vector<DVec3> struck;
    for (int i = 0; i < 4; ++i) {
        const Vec3 at = rotate(turn, Vec3{(-3.0f + 2.0f * static_cast<float>(i)) * 1.5f, 1.5f, 1.5f});
        struck.push_back({at.x, at.y, at.z});
        GIANT_CHECK(f.strike(id, 0u, struck.back(), side, 600.0f));
    }
    const std::vector<render::Decal> before = f.decals();
    GIANT_CHECK(before.size() == 8 && f.physics.marks().size() == 4);
    // Hard enough to break it: seen in the frame it breaks, each is where it was, on its own piece.
    GIANT_CHECK(f.run("impact", {{"point", {0, 1.5, 0}}, {"radius", 12}, {"impulse", 9000}}).value["loosened"].get<u32>() >= 1);
    const std::vector<render::Decal> after = f.decals();
    std::array<int, 5> on{};
    for (const DamageMarks::Mark& m : f.physics.marks().marks().at(id)) ++on[std::min<u32>(m.piece, 4)];
    GIANT_CHECK(on[0] == 0 && on[1] >= 1 && on[2] >= 1 && on[3] >= 1 && on[4] >= 1);
    for (const DVec3& at : struck) {
        double nearest = 1e9;
        for (const render::Decal& d : after) {
            if (apart(d.position, at) < nearest) nearest = apart(d.position, at);
        }
        GIANT_CHECK(nearest < 0.02);
    }
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1}}).ok && f.decals().size() >= 8);
}

GIANT_TEST("damage marks: a bullet leaves a small one; a deleted wall's marks go") {
    Fixture f;
    const world::EntityId wall = f.create({{"shape", "cube"}, {"position", {0, 2, 0}}, {"scale", {4, 4, 1}}, {"surface", "concrete"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.run("fire", {{"origin", {0, 2, 6}}, {"direction", {0, 0, -1}}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.physics.marks().size() == 1);
    if (f.physics.marks().size() == 1) {
        const DamageMarks::Mark& m = f.physics.marks().marks().at(wall)[0];
        GIANT_CHECK(m.size >= 0.05f && m.size <= 0.35f && std::fabs(m.at.z - 0.5f) < 0.01f);
    }
    GIANT_CHECK(f.run("delete_entities", {{"ids", {wall}}}).ok);
    GIANT_CHECK(f.decals().empty() && f.physics.marks().size() == 0);
}

GIANT_TEST("damage marks: a storm of blows on many things keeps its bounds") {
    Fixture f;
    std::mt19937 rng(20261224);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const char* surfaces[] = {"concrete", "metal", "glass", "wood", "flesh", "standard"};
    std::vector<world::EntityId> ids;
    for (int i = 0; i < 60; ++i) {
        ids.push_back(f.create({{"shape", "cube"}, {"position", {3 * (i % 10), 1, 3 * (i / 10)}}, {"rotation", {{"pitch", 0}, {"yaw", 6 * i}, {"roll", 0}}}, {"surface", surfaces[i % 6]}}));
    }
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    DamageMarks& marks = f.physics.marks();
    GIANT_CHECK(f.run("set_damage_marks", {{"most", 300}}).ok);
    u32 made = 0;
    for (int frame = 0; frame < 120; ++frame) {
        marks.begin_frame();
        u32 this_frame = 0;
        for (int b = 0; b < 200; ++b) {
            const world::EntityId id = ids[rng() % ids.size()];
            const world::Entity* e = f.state.scene.find(id);
            if (e == nullptr) continue;
            const Vec3 out = normalize_or_zero(Vec3{unit(rng), unit(rng), unit(rng)});
            const float blow = std::pow(10.0f, 4.0f * unit(rng) + 3.0f); // 0.1 to 10^7
            const DVec3 at = e->transform.position + DVec3{out.x * 0.5, out.y * 0.5, out.z * 0.5};
            this_frame += f.strike(id, std::nullopt, at, out, blow) ? 1u : 0u;
        }
        GIANT_CHECK(this_frame <= DamageMarks::k_most_a_frame);
        made += this_frame;
        if (frame % 20 == 19) GIANT_CHECK(f.run("delete_entities", {{"ids", {ids[static_cast<usize>(frame / 20)]}}}).ok);
        const std::vector<render::Decal> d = f.decals();
        usize held = 0;
        for (const auto& [id, list] : marks.marks()) held += list.size();
        GIANT_CHECK(held == marks.size() && held <= 300 && d.size() <= 2 * held);
        for (const render::Decal& one : d) {
            GIANT_CHECK(std::isfinite(one.position.x) && std::fabs(length(rotate(one.rotation, {1.0f, 0.0f, 0.0f})) - 1.0f) < 1e-3f);
            GIANT_CHECK(one.size.x > 0.0f && one.size.x <= 1.5f * 3.0f * DamageMarks::k_max_size && one.size.z > 0.0f);
        }
    }
    GIANT_CHECK(made > 1000);
}

GIANT_TEST("damage marks: none on her limbs, and a blast in one marks what is round it; a driven thing's go with it; one thing keeps so many") {
    Fixture f;
    const world::EntityId wall = f.create({{"shape", "cube"}, {"position", {0, 2, -3}}, {"scale", {8, 4, 0.5}}, {"surface", "concrete"}});
    const world::EntityId her = f.create({{"shape", "cube"}, {"position", {50, 2, 0}}, {"body", "none"}});
    const world::EntityId prop = f.create({{"shape", "cube"}, {"position", {20, 2, 0}}, {"scale", {2, 2, 2}}, {"surface", "concrete"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    // A limb of hers all round the blast.
    sim::BodyDesc limb;
    limb.motion = sim::Motion::kinematic;
    limb.position = {0.0, 1.0, 0.0};
    limb.parts.push_back({sim::SphereShape{1.0f}});
    const sim::BodyId body = f.physics.world().add(limb);
    f.physics.set_stand_in(body, her);
    GIANT_CHECK(f.run("impact", {{"point", {0, 1, 0}}, {"radius", 8}, {"impulse", 5000}}).ok);
    GIANT_CHECK(f.physics.marks().marks().count(wall) == 1 && f.physics.marks().marks().count(her) == 0);
    // Shot: no cracks on her.
    const usize before = f.physics.marks().size();
    GIANT_CHECK(f.run("fire", {{"origin", {0, 1, 6}}, {"direction", {0, 0, -1}}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.physics.marks().size() == before && f.physics.marks().marks().count(her) == 0);
    // Moved by a cutscene: marked where it is, and the mark goes on with it.
    world::Transform at = f.state.scene.find(prop)->transform;
    const auto sent = [&] {
        for (int i = 0; i < 4; ++i) { // (its body made again as a driven one first)
            f.physics.drive_posed(f.state.scene, {{prop, at}}, 1.0 / 60.0);
            GIANT_CHECK(f.run("step_physics", {{"seconds", 0.02}}).ok);
        }
    };
    at.position = {30.0, 2.0, 0.0};
    sent();
    f.physics.marks().begin_frame();
    GIANT_CHECK(f.strike(prop, std::nullopt, {30.0, 3.0, 0.0}, {0.0f, 1.0f, 0.0f}, 2000.0f));
    const auto nearest = [&](const DVec3& to) {
        double best = 1e9;
        for (const render::Decal& d : f.decals()) best = std::min(best, apart(d.position, to));
        return best;
    };
    GIANT_CHECK(nearest({30.0, 3.0, 0.0}) < 0.01);
    at.position = {34.0, 5.0, 1.0};
    sent();
    GIANT_CHECK(nearest({34.0, 6.0, 1.0}) < 0.01 && nearest({30.0, 3.0, 0.0}) > 1.0);
    // A big slab struck all over: so many kept on it, however many may be in all.
    GIANT_CHECK(f.run("set_damage_marks", {{"clear", true}, {"most", 16384}}).ok);
    const world::EntityId slab = f.create({{"shape", "cube"}, {"position", {0, -1, 500}}, {"scale", {400, 1, 400}}, {"surface", "concrete"}});
    for (int i = 0; i < 3000; ++i) {
        if (i % 60 == 0) f.physics.marks().begin_frame();
        GIANT_CHECK(f.strike(slab, std::nullopt, {-195.0 + 6.0 * (i % 60), -0.5, 305.0 + 6.0 * (i / 60)}, {0.0f, 1.0f, 0.0f}, 400.0f));
    }
    GIANT_CHECK(f.physics.marks().size() == DamageMarks::k_most_on_one);
}

GIANT_TEST("damage marks: rubble does not crack again as it tumbles, a bullet still marks it") {
    Fixture f;
    f.create({{"shape", "cube"}, {"position", {0, -0.5, 0}}, {"scale", {60, 1, 60}}, {"surface", "dirt"}});
    const Json block = {{"shape", "cube"}, {"position", {0, 6, 0}}, {"scale", {1, 1, 1}}, {"surface", "concrete"}};
    GIANT_CHECK(f.run("create_kit", {{"name", "block"}, {"pieces", {block}}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "block"}, {"breakable", true}, {"strength", 1000}}).ok);
    const world::EntityId id = f.create({{"kit", "block"}, {"position", {0, 0, 5}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.run("impact", {{"point", {0, 6, 3}}, {"radius", 4}, {"impulse", 20000}}).value["loosened"] == 1);
    const usize then = f.physics.marks().size();
    GIANT_CHECK(f.run("step_physics", {{"seconds", 3.0}}).ok && f.physics.marks().size() == then);
    const DVec3 at = f.physics.piece_poses().at(id)[0].at.position;
    GIANT_CHECK(at.y < 1.0);
    GIANT_CHECK(f.run("fire", {{"origin", {at.x, at.y + 5.0, at.z}}, {"direction", {0, -1, 0}}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.physics.marks().size() == then + 1);
}

GIANT_TEST("damage marks: a mark wider than the loose piece it is on goes with the fall, one that fits stays") {
    Fixture f;
    f.create({{"shape", "cube"}, {"position", {0, -0.5, 0}}, {"scale", {60, 1, 60}}, {"surface", "dirt"}});
    f.state.scene.destruction.glass_shatters = false; // (the one piece of glass is to come loose as it is)
    // (A shard's worth of glass, and a slab that carries its marks.)
    const Json small = {{"shape", "cube"}, {"position", {0, 3, 0}}, {"scale", {0.3, 0.3, 0.02}}, {"surface", "glass"}};
    const Json large = {{"shape", "cube"}, {"position", {0, 3, 0}}, {"scale", {4, 4, 0.3}}, {"surface", "concrete"}};
    GIANT_CHECK(f.run("create_kit", {{"name", "shard"}, {"pieces", {small}}}).ok && f.run("create_kit", {{"name", "slab"}, {"pieces", {large}}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "shard"}, {"breakable", true}, {"strength", 20000}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "slab"}, {"breakable", true}, {"strength", 20000}}).ok);
    const world::EntityId shard = f.create({{"kit", "shard"}, {"position", {0, 0, 0}}});
    const world::EntityId slab = f.create({{"kit", "slab"}, {"position", {20, 0, 0}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    // A web of a metre on the shard, cracks of a metre or so on the slab.
    const float blow = 3000.0f;
    GIANT_CHECK(DamageMarks::size_of(DamageMarks::Kind::web, blow, false) > DamageMarks::k_most_of_loose * 0.3f);
    GIANT_CHECK(DamageMarks::size_of(DamageMarks::Kind::cracks, blow, false) < DamageMarks::k_most_of_loose * 4.0f);
    GIANT_CHECK(f.strike(shard, 0, {0.0, 3.0, 0.01}, {0, 0, 1}, blow) && f.strike(slab, 0, {20.0, 3.0, 0.15}, {0, 0, 1}, blow));
    GIANT_CHECK(f.physics.marks().size() == 2 && !f.decals().empty());
    // Standing, both show theirs, the shard's too: the pane round it is what it would be on.
    GIANT_CHECK(f.physics.marks().size() == 2);
    GIANT_CHECK(f.run("impact", {{"point", {0, 3, 1}}, {"radius", 2}, {"impulse", 1.0e6}}).value["loosened"] == 1);
    GIANT_CHECK(f.run("impact", {{"point", {20, 3, 1}}, {"radius", 3}, {"impulse", 1.0e7}}).value["loosened"] == 1);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    const usize before = f.physics.marks().size(); // (the blasts may mark the slab again)
    (void)f.decals();
    GIANT_CHECK(f.physics.marks().size() == before - 1);
    GIANT_CHECK(!f.physics.marks().marks().contains(shard) || f.physics.marks().marks().at(shard).empty());
    GIANT_CHECK(f.physics.marks().marks().contains(slab) && !f.physics.marks().marks().at(slab).empty());
}

GIANT_TEST("damage marks: pieces that come down still joined keep a crack wider than one of them") {
    Fixture f;
    f.create({{"shape", "cube"}, {"position", {0, -0.5, 0}}, {"scale", {60, 1, 60}}, {"surface", "dirt"}});
    // A foot, and two blocks side by side on it: the foot knocked out, they come down as one.
    Json pieces = Json::array();
    pieces.push_back({{"shape", "cube"}, {"position", {0, 0.5, 0}}, {"scale", {2, 1, 0.3}}, {"surface", "concrete"}});
    pieces.push_back({{"shape", "cube"}, {"position", {-0.5, 1.5, 0}}, {"scale", {1, 1, 0.3}}, {"surface", "concrete"}});
    pieces.push_back({{"shape", "cube"}, {"position", {0.5, 1.5, 0}}, {"scale", {1, 1, 0.3}}, {"surface", "concrete"}});
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", pieces}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 20000}}).ok);
    const world::EntityId wall = f.create({{"kit", "wall"}, {"position", {0, 0, 0}}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.1}}).ok);
    const float blow = 15000.0f;
    GIANT_CHECK(DamageMarks::size_of(DamageMarks::Kind::cracks, blow, false) > DamageMarks::k_most_of_loose * 1.0f);
    GIANT_CHECK(f.strike(wall, 1, {-0.4, 1.5, 0.15}, {0, 0, 1}, blow));
    GIANT_CHECK(f.run("impact", {{"point", {0, 0.3, 0.4}}, {"radius", 0.5}, {"impulse", 1.0e6}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.3}}).ok);
    const Json p = f.run("get_physics").value;
    GIANT_CHECK(p["chunks"].get<u32>() >= 1);
    (void)f.decals(); // (the blast's own mark on the foot, loose by itself, may go: not asked here)
    const auto on = f.physics.marks().marks().find(wall);
    GIANT_CHECK(on != f.physics.marks().marks().end() && std::any_of(on->second.begin(), on->second.end(), [](const DamageMarks::Mark& m) { return m.piece == 1 && m.size > DamageMarks::k_most_of_loose; }));
}
