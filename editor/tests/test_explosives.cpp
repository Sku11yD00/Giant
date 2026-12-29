// Charges and explosions, and the sledgehammer: what a player breaks buildings with.
#include "../src/audio_state.h"
#include "../src/break_effects.h"
#include "../src/building_commands.h"
#include "../src/editor_commands.h"
#include "../src/effects_state.h"
#include "../src/explosives.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    EffectsState effects;
    AudioState audio;
    BreakEffects breaking;
    Explosives explosives;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        state.effects = &effects;
        state.audio = &audio;
        state.break_effects = &breaking;
        state.explosives = &explosives;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        state.camera.position = {0.0, 1.5, 4.0};
        state.camera.yaw_degrees = 0.0f;
        state.camera.pitch_degrees = 0.0f;
        (void)ok("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}});
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    Json ok(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = run(name, args);
        if (!r.ok) std::printf("  %s: %s\n", name, r.error.c_str());
        GIANT_CHECK(r.ok);
        return r.ok ? r.value : Json::object();
    }
    // A house of `storeys`: four corner pillars and a slab each, 6 m square; pillars' pieces first.
    world::EntityId frame_house(int storeys, const DVec3& at, const char* name = "house") {
        if (state.scene.find_kit(name) == nullptr) {
            world::Kit k;
            k.name = name;
            k.breakable = true;
            const auto add = [&k](const DVec3& p, const Vec3& s) {
                world::KitPiece piece;
                piece.shape = world::Shape::cube;
                piece.transform.position = p;
                piece.transform.scale = s;
                piece.material.surface = world::Surface::concrete;
                k.pieces.push_back(piece);
            };
            for (int s = 0; s < storeys; ++s) {
                for (const double x : {-2.75, 2.75}) {
                    for (const double z : {-2.75, 2.75}) add({x, s * 3.0 + 1.35, z}, {0.5f, 2.7f, 0.5f});
                }
                for (const double x : {-1.5, 1.5}) {
                    for (const double z : {-1.5, 1.5}) add({x, s * 3.0 + 2.85, z}, {3.0f, 0.3f, 3.0f});
                }
            }
            state.scene.kits.push_back(k);
        }
        world::Entity e;
        e.shape = world::Shape::kit;
        e.kit = name;
        e.transform.position = at;
        return state.scene.add(e);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) {
            (void)run("step_physics", {{"seconds", 1.0 / 60.0}});
            effects.update(state.scene, state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
            breaking.update(state, 1.0 / 60.0);
            (void)effects.take();
        }
    }
    usize down(world::EntityId id) {
        const auto it = physics.piece_poses().find(id);
        return it == physics.piece_poses().end() ? 0 : it->second.size();
    }
};

} // namespace

GIANT_TEST("swing: a sledgehammer breaks a panel in three, knocks a loose thing, misses past its reach") {
    Fixture f;
    world::Kit wall;
    wall.name = "wall";
    wall.breakable = true;
    for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 3; ++x) {
            world::KitPiece p;
            p.shape = world::Shape::cube;
            p.transform.position = {x - 1.0, y + 0.5, 0.0};
            p.transform.scale = {1.0f, 1.0f, 0.2f};
            p.material.surface = world::Surface::brick;
            wall.pieces.push_back(p);
        }
    }
    f.state.scene.kits.push_back(wall);
    world::Entity e;
    e.shape = world::Shape::kit;
    e.kit = "wall";
    const world::EntityId id = f.state.scene.add(e);
    GIANT_CHECK(!f.run("swing").ok); // (not simulating)
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    f.state.camera.position = {0.0, 1.5, 4.0};
    GIANT_CHECK(f.ok("swing")["hit"] == false); // 4 m off
    f.state.camera.position = {0.0, 1.5, 2.0};
    for (int blow = 0; blow < 3; ++blow) {
        const Json r = f.ok("swing");
        GIANT_CHECK(r["hit"] == true && r["entity"] == id && r["piece"] == 4 && r["surface"] == "brick");
        GIANT_CHECK((r["loosened"] > 0) == (blow == 2));
        f.frames(5);
    }
    GIANT_CHECK(f.down(id) == 1 && f.breaking.counts().drawn > 2 && f.breaking.counts().heard > 1);
    f.frames(60);
    // Thrown the way it was struck.
    GIANT_CHECK(f.physics.piece_poses().at(id)[0].at.position.z < -0.5);
    const Json crate = f.ok("create_entity", {{"shape", "cube"}, {"position", {10, 0.5, 0}}, {"body", "dynamic"}, {"mass", 50}});
    f.frames(2);
    GIANT_CHECK(f.ok("swing", {{"origin", {10, 0.5, 2}}, {"direction", {0, 0, -1}}})["hit"] == true);
    f.frames(30);
    GIANT_CHECK(f.physics.poses().at(crate["id"].get<world::EntityId>()).position.z < -0.3);
    GIANT_CHECK(!f.run("swing", {{"direction", {0, 0, 0}}}).ok && !f.run("swing", {{"impulse", 0}}).ok);
}

GIANT_TEST("explosives: charges on the pillars of a house bring it down; one goes with a falling piece; fuses, remote and disarming") {
    Fixture f;
    const world::EntityId house = f.frame_house(4, {0.0, 0.0, 0.0});
    const world::EntityId far_one = f.frame_house(4, {60.0, 0.0, 0.0});
    GIANT_CHECK(!f.run("plant_explosive").ok && !f.run("explode", {{"position", {0, 0, 0}}}).ok); // (not simulating)
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    std::vector<u32> ids;
    for (const double x : {-2.75, 2.75}) {
        const Json c = f.ok("plant_explosive", {{"origin", {x, 1.0, 5.0}}, {"direction", {0, 0, -1}}, {"kilograms", 2.0}});
        GIANT_CHECK(c["on"] == house && c["piece"].is_number() && c["fuse"].is_null());
        ids.push_back(c["id"].get<u32>());
    }
    GIANT_CHECK(!f.run("plant_explosive", {{"origin", {20.0, 1.0, 5.0}}, {"direction", {0, 1, 0}}}).ok); // nothing there
    f.frames(30);
    GIANT_CHECK(f.down(house) == 0 && f.ok("get_explosives")["charges"].size() == 2);
    const Json spare = f.ok("plant_explosive", {{"position", {200, 0.1, 0}}, {"fuse", 0.5}});
    GIANT_CHECK(f.ok("detonate", {{"ids", {spare["id"]}}, {"disarm", true}})["count"] == 1);
    GIANT_CHECK(f.ok("detonate", {{"ids", Json::array()}})["count"] == 0);
    GIANT_CHECK(f.ok("detonate")["count"] == 2);
    f.frames(480);
    std::printf("  two pillars blown out: %zu of 32 down\n", f.down(house));
    GIANT_CHECK(f.down(house) > 20 && f.down(far_one) == 0 && f.explosives.blasts() == 2);
    // On a top slab, let go with it: it falls, and goes off where that lies.
    const Json on_top = f.ok("plant_explosive", {{"origin", {61.5, 14.0, 1.5}}, {"direction", {0, -1, 0}}, {"kilograms", 0.2}, {"fuse", 30.0}});
    GIANT_CHECK(on_top["on"] == far_one && on_top["position"][1] > 11.9);
    (void)f.ok("explode", {{"position", {60, 0.5, 0}}, {"kilograms", 20}});
    f.frames(300);
    const Json left = f.ok("get_explosives")["charges"];
    if (!left.empty()) GIANT_CHECK(left[0]["position"][1] < 11.0);
    // Stopped, or another run or scene in the same frame: none left.
    (void)f.ok("simulate", {{"on", false}});
    f.explosives.update(f.state, 1.0 / 60.0);
    GIANT_CHECK(f.ok("get_explosives")["charges"].empty());
}

GIANT_TEST("explosives: a grey-box house's gable end breaks by its columns, each a body of a real size") {
    Fixture f;
    register_building_commands(f.commands, f.state);
    (void)f.ok("make_grey_box_set");
    const Json house = f.ok("build_building", {{"set", "grey box"},
                                               {"points", {{100, 0, 0}, {112, 0, 0}, {112, 0, 8}, {100, 0, 8}}},
                                               {"roof", "gable"}});
    std::vector<world::EntityId> gables;
    for (const Json& id : house["ids"]) {
        const world::Entity* e = f.state.scene.find(id.get<world::EntityId>());
        if (e != nullptr && e->name == "gable") gables.push_back(e->id);
    }
    GIANT_CHECK(gables.size() == 2);
    if (gables.size() != 2) return;
    (void)f.ok("simulate", {{"on", true}});
    f.frames(30);
    GIANT_CHECK(f.down(gables[0]) == 0 && f.down(gables[1]) == 0);
    // A charge at the middle of one end, just outside it.
    const DVec3 at = f.state.scene.find(gables[0])->transform.position;
    const double x = at.x < 106.0 ? at.x - 0.6 : at.x + 0.6;
    (void)f.ok("explode", {{"position", {x, 4.0, 4.0}}, {"kilograms", 30}});
    f.frames(240);
    const usize near_end = f.down(gables[0]);
    std::printf("  gable columns down: %zu at the blast, %zu at the far end\n", near_end, f.down(gables[1]));
    GIANT_CHECK(near_end >= 2 && near_end <= 4); // (its columns: 4 for a 4 m module, never its two whole halves more)
    const auto it = f.physics.piece_poses().find(gables[0]);
    if (it != f.physics.piece_poses().end()) {
        for (const sim::PiecePose& pose : it->second) {
            GIANT_CHECK(pose.piece >= 2); // (a column, not a whole half)
            const DVec3 p = pose.at.position;
            GIANT_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && p.y > -1.0 && p.y < 40.0);
        }
    }
}

GIANT_TEST("explosives: a charge on a thrown thing goes with it; one near a blast is set off, one far is not") {
    Fixture f;
    (void)f.ok("simulate", {{"on", true}});
    const world::EntityId grenade = f.ok("create_entity", {{"shape", "sphere"}, {"scale", {0.1, 0.1, 0.1}}, {"position", {0, 20, 0}}, {"body", "dynamic"}})["id"];
    f.frames(2);
    (void)f.ok("plant_explosive", {{"on", grenade}, {"fuse", 10.0}, {"kilograms", 0.2}});
    f.frames(60);
    const double y = f.ok("get_explosives")["charges"][0]["position"][1].get<double>();
    GIANT_CHECK(y < 16.5 && y > 10.0); // (fallen five metres in a second)
    (void)f.ok("detonate", {{"disarm", true}});
    // A row, each in reach of the next: they go off one after another, the last one apart does not.
    for (int k = 0; k < 6; ++k) (void)f.ok("plant_explosive", {{"position", {k * 1.5, 0.3, 50.0}}});
    (void)f.ok("plant_explosive", {{"position", {30.0, 0.3, 50.0}}});
    GIANT_CHECK(f.ok("explode", {{"position", {-1.0, 0.3, 50.0}}})["set_off"] == 1);
    f.frames(60);
    GIANT_CHECK(f.ok("get_explosives")["charges"].size() == 1 && f.explosives.blasts() == 7);
}

GIANT_TEST("explosives: what is loose is thrown; a bigger one throws bigger fire; a script stepping time burns fuses") {
    Fixture f;
    const world::EntityId crate = f.ok("create_entity", {{"shape", "cube"}, {"position", {0, 0.5, 0}}, {"body", "dynamic"}, {"mass", 20}})["id"];
    (void)f.ok("simulate", {{"on", true}});
    f.frames(5);
    (void)f.ok("explode", {{"position", {1.5, 0.5, 0}}});
    f.frames(60);
    GIANT_CHECK(f.physics.poses().at(crate).position.x < -3.0);
    // The extra of 27 kg is asked for in the frame's own time for it, not before the effects are begun anew.
    f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
    (void)f.effects.take();
    (void)f.ok("explode", {{"position", {60, 0.5, 0}}, {"kilograms", 27}});
    f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
    f.breaking.update(f.state, 1.0 / 60.0);
    float biggest = 0.0f;
    for (const render::ParticleBurst& b : f.effects.take()) {
        if (b.style == *f.effects.style_index("explosion")) biggest = std::max(biggest, b.size_scale);
    }
    GIANT_CHECK(biggest > 2.9f);
    (void)f.ok("plant_explosive", {{"position", {100, 0.5, 0}}, {"fuse", 5.0}});
    (void)f.ok("step_physics", {{"seconds", 6.0}});
    GIANT_CHECK(f.explosives.blasts() == 3 && f.explosives.charges().empty());
}

GIANT_TEST("explosives: charges do not outlive the run or the scene, nor jump when their kit is made anew, nor hang in the air") {
    Fixture f;
    const world::EntityId house = f.frame_house(4, {0.0, 0.0, 0.0});
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    (void)f.ok("plant_explosive", {{"position", {1, 0.1, 9}}, {"fuse", 60.0}});
    (void)f.ok("simulate", {{"on", false}});
    (void)f.ok("simulate", {{"on", true}});
    GIANT_CHECK(f.ok("get_explosives")["charges"].empty());
    // By `on` and a place: its nearest piece.
    const Json c = f.ok("plant_explosive", {{"on", house}, {"position", {1.5, 12.05, 1.5}}});
    GIANT_CHECK(c["piece"] == 31);
    // Its kit's pieces in another order: it comes down to what is under it, not to where that number is now.
    Json turned = Json::array();
    const std::vector<world::KitPiece> pieces = f.state.scene.find_kit("house")->pieces;
    for (auto p = pieces.rbegin(); p != pieces.rend(); ++p) {
        const world::Transform& t = p->transform;
        turned.push_back({{"shape", "cube"}, {"position", {t.position.x, t.position.y, t.position.z}}, {"scale", {t.scale.x, t.scale.y, t.scale.z}}, {"surface", "concrete"}});
    }
    (void)f.ok("create_kit", {{"name", "house"}, {"pieces", turned}, {"breakable", true}, {"replace", true}});
    f.frames(60);
    const Json now = f.ok("get_explosives")["charges"];
    GIANT_CHECK(now.size() == 1 && now[0]["position"][1] > 11.9 && now[0]["position"][1] < 12.2);
    // What it is on is taken away: it falls to the ground.
    (void)f.ok("delete_entities", {{"ids", {house}}});
    f.frames(180);
    GIANT_CHECK(f.ok("get_explosives")["charges"][0]["position"][1] < 0.2);
}

GIANT_TEST("explosives: bad numbers are refused, no more than the most, and a hundred at once do not stall a frame") {
    Fixture f;
    for (int k = 0; k < 16; ++k) (void)f.frame_house(6, {(k % 4) * 12.0, 0.0, (k / 4) * 12.0}, "tower");
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    for (const Json& bad : {Json{{"position", {0, 0, 0}}, {"kilograms", 0}}, Json{{"position", {0, 0, 0}}, {"kilograms", -1}},
                            Json{{"position", {0, 0, 0}}, {"radius", 0}}, Json{{"position", {0, 0, 0}}, {"kilograms", 1e12}}}) {
        GIANT_CHECK(!f.run("explode", bad).ok && !f.run("plant_explosive", bad).ok);
    }
    const float nan = std::numeric_limits<float>::quiet_NaN();
    GIANT_CHECK(!f.explosives.explode(f.state, {nan, {}, {}}, {}).has_value() && !f.explosives.plant(f.state, {}, {std::nan(""), 0, 0}, 0, {}, 1.0));
    for (usize k = 0; k < Explosives::k_most_charges; ++k) {
        GIANT_CHECK(f.run("plant_explosive", {{"position", {static_cast<double>(k % 16) * 3.0, 0.3, static_cast<double>(k / 16) * 3.0}}, {"kilograms", 3}}).ok);
    }
    GIANT_CHECK(!f.run("plant_explosive", {{"position", {0, 0, 0}}}).ok);
    (void)f.ok("detonate");
    double worst = 0.0;
    for (int i = 0; i < 120; ++i) {
        const giant::test::Work work;
        f.explosives.update(f.state, 1.0 / 60.0);
        worst = std::max(worst, work.ms());
        f.frames(1);
    }
    std::printf("  256 charges in a town of 16: worst frame of blasts %.1f ms, %llu went off\n", worst, static_cast<unsigned long long>(f.explosives.blasts()));
    GIANT_CHECK(f.explosives.blasts() == Explosives::k_most_charges && giant::test::in_time(worst < 60.0));
}

GIANT_TEST("explosives: no two blasts look alike: each throws its own tongues of fire") {
    Fixture f;
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    const auto update = [&f] { f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); }); };
    std::vector<std::vector<Vec3>> ways;
    for (int k = 0; k < 6; ++k) {
        (void)f.ok("explode", {{"position", {20.0 * k, 2.0, 0}}, {"kilograms", 1.0}});
        update();
        f.breaking.update(f.state, 1.0 / 60.0);
        std::vector<Vec3> way;
        for (const render::ParticleBurst& b : f.effects.take()) {
            if (b.style == *f.effects.style_index("explosion") && b.cone_degrees < 40.0f) {
                way.push_back(b.direction);
                GIANT_CHECK(b.speed_max > b.speed_min && b.size_scale > 0.0f && std::fabs(length(b.direction) - 1.0f) < 1e-3f);
            }
        }
        GIANT_CHECK(way.size() >= 3 && way.size() <= 6);
        for (const std::vector<Vec3>& other : ways) GIANT_CHECK(!way.empty() && !other.empty() && length(way[0] - other[0]) > 1e-3f);
        ways.push_back(way);
    }
}

GIANT_TEST("explosives: a big one keeps its fireball among many small ones at once, and leaves room for dust") {
    Fixture f;
    (void)f.ok("simulate", {{"on", true}});
    f.frames(2);
    for (int k = 0; k < 40; ++k) (void)f.ok("explode", {{"position", {10.0 * k, 2.0, 0}}, {"kilograms", 0.5}});
    (void)f.ok("explode", {{"position", {0, 2.0, 60}}, {"kilograms", 1000}});
    f.effects.update(f.state.scene, f.state.camera.position, 1.0 / 60.0, [](double, double) { return std::optional<double>(0.0); });
    f.breaking.update(f.state, 1.0 / 60.0);
    float biggest = 0.0f;
    for (const render::ParticleBurst& b : f.effects.take()) {
        if (b.style == *f.effects.style_index("explosion")) biggest = std::max(biggest, b.size_scale);
    }
    GIANT_CHECK(biggest > 9.0f && f.effects.stats().breaks <= f.effects.break_births_per_frame / 2);
}
