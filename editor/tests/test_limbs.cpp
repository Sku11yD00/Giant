// A giant's limbs as bodies: made for one big enough, moved with her,
// made again as she grows, gone when she is small, hidden or fallen; the
// player is kept out of her, stands on her and is carried, climbs her.
#include "../src/animation_state.h"
#include "../src/editor_commands.h"
#include "../src/growth_state.h"
#include "../src/hand_state.h"
#include "../src/limb_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/pose_math.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::string figure_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_limb_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "reacher.glb";
    const std::vector<u8> bytes = geometry::testing::skinned_reacher();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

constexpr double k_frame = 1.0 / 60.0;

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    GrowthState growth;
    HandState hands;
    LimbState limbs;
    EditorState state;
    std::string file = figure_file();
    Fixture() {
        state.meshes = &meshes;
        state.animation = &animation;
        state.physics = &physics;
        state.play = &play;
        state.growth = &growth;
        state.hands = &hands;
        state.limbs = &limbs;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_hand_commands(commands, state);
        register_limb_commands(commands, state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    // A figure with no body of its own (as a walker's or a follower's entity).
    world::EntityId figure(double x = 0.0, double z = 0.0) {
        const ai::CommandResult r =
            run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}, {"body", "none"}});
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    HandState::Around around() { return {state.scene, physics, animation, meshes, &growth, nullptr, &play}; }
    void frame(double seconds = k_frame) {
        const world::SceneChanges changes = state.scene.take_changes();
        const bool playing = play.before_step(state.scene, state.camera, state.scene_generation, seconds);
        physics.update(state.scene, changes, seconds);
        if (playing) play.after_step(state.camera, seconds);
        growth.place(state.scene, {&physics.poses()}, nullptr);
        hands.update(around(), seconds);
        animation.update(state.scene, meshes, changes, seconds);
        hands.follow(around(), seconds);
        const auto played = play.player();
        limbs.update({state.scene, physics, animation, meshes, &growth, nullptr, &hands,
                      played ? played->position : state.camera.position, seconds});
        growth.update(state.scene, physics.simulating(), physics.runs(), seconds);
    }
    void frames(double seconds) {
        for (int i = 0; i < static_cast<int>(seconds / k_frame + 0.5); ++i) frame();
    }
    void simulate() {
        GIANT_CHECK(run("simulate", {{"on", true}}).ok);
        growth.follow(state.scene, true, physics.runs());
        frame();
    }
    void start_play(const DVec3& eye) {
        state.camera.position = eye;
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        for (int i = 0; i < 240 && play.waiting_for_ground(); ++i) frame();
        frames(0.5);
        GIANT_CHECK(play.playing() && !play.waiting_for_ground());
    }
    sim::CharacterState player() {
        const auto p = play.player();
        GIANT_CHECK(p.has_value());
        return p ? *p : sim::CharacterState{};
    }
    // What a ray straight down at (x, z) from `from` up meets first.
    std::optional<sim::RayHit> under(double x, double z, double from) {
        return physics.world().raycast({x, from, z}, {0.0f, -1.0f, 0.0f}, from + 10.0);
    }
};

} // namespace

GIANT_TEST("limbs: a giant with no body of its own gets a body for each bone thick enough, a person none; off, hidden or small they go") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId bodied = f.run("create_entity", {{"shape", "mesh"}, {"mesh", f.file}, {"position", {80.0, 0.0, 0.0}}}).value["id"];
    f.simulate();
    f.frames(0.2);
    // A person: none.
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.limbs.bodies_of(id) == 0);
    GIANT_CHECK(!f.under(0.0, 0.0, 100.0) || f.physics.world().user(f.under(0.0, 0.0, 100.0)->body) != id);
    // Grown 25 times: made over a few frames (24 a frame at most), every capsule 0.1 m thick or more.
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    GIANT_CHECK(f.growth.grow(f.state.scene, bodied, 25.0f, 0.0).empty());
    f.frame();
    f.frame();
    const u32 first = f.limbs.stats().bodies;
    GIANT_CHECK(first > 0 && first <= 2 * k_limbs_a_frame);
    // (Her hulls' shapes are made within a millisecond a frame, her capsules standing in till
    // then: a slow (debug) build's take more frames.)
    f.frames(1.5);
    const LimbState::Stats st = f.limbs.stats();
    GIANT_CHECK(st.giants == 1 && st.bodies >= 12 && st.bodies == f.limbs.bodies_of(id) && st.waiting == 0 && st.left_out == 0);
    GIANT_CHECK(f.limbs.bodies_of(bodied) == 0); // (its `body` is not none: left to whatever body that gives it)
    // A ray from above meets her head, hers by its user value and by owner().
    const auto head = f.under(0.0, 0.0, 100.0);
    GIANT_CHECK(head && head->point.y > 38.0 && head->point.y < 48.0);
    GIANT_CHECK(head && f.physics.world().user(head->body) == id && f.limbs.owner(head->body) == id);
    // The raycast command names her, and a bullet would meet flesh.
    ai::CommandResult shot = f.run("raycast", {{"origin", {0.0, 100.0, 0.0}}, {"direction", {0.0, -1.0, 0.0}}});
    GIANT_CHECK(shot.ok && shot.value["entity"] == id);
    GIANT_CHECK(head && f.physics.entity_of(head->body) == id && f.physics.surface_of(*head) == world::Surface::flesh);
    // A crate between where she stands and where she will be put is not struck as she is put there (no sweep across).
    const world::EntityId crate = f.run("create_entity", {{"shape", "cube"}, {"position", {15.0, 0.5, 0.0}}, {"body", "dynamic"}}).value["id"];
    f.frames(0.5);
    f.frame(0.001); // (a frame too short for a step: her limbs' moves wait, and must not be made after she is put elsewhere)
    // Moved: her bodies are where she is a frame later.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {30.0, 0.0, 0.0}}}).ok);
    f.frames(0.1);
    const auto moved = f.under(30.0, 0.0, 100.0);
    GIANT_CHECK(moved && moved->point.y > 38.0 && f.limbs.owner(moved->body) == id);
    const auto left = f.under(0.0, 0.0, 100.0);
    GIANT_CHECK(left && left->point.y < 1.0);
    {
        const auto at = f.physics.poses().find(crate);
        GIANT_CHECK(at != f.physics.poses().end() && std::fabs(at->second.position.x - 15.0) < 0.05 &&
                    std::fabs(at->second.position.z) < 0.05);
    }
    // The command reports and turns them off and on.
    ai::CommandResult r = f.run("get_limbs", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["bodies"] == st.bodies && r.value["entity"]["bodies"] == st.bodies && r.value["on"] == true);
    r = f.run("set_limbs", {{"on", false}});
    GIANT_CHECK(r.ok && r.value["on"] == false);
    f.frame();
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.under(30.0, 0.0, 100.0)->point.y < 1.0);
    GIANT_CHECK(f.run("set_limbs", {{"on", true}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == st.bodies);
    // `most` lowered while they are there: the rest go.
    GIANT_CHECK(f.run("set_limbs", {{"most", 5}}).ok);
    f.frame();
    GIANT_CHECK(f.limbs.stats().bodies == 5 && f.limbs.stats().left_out == st.bodies - 5 && f.physics.world().size() == 1 + 1 + 5);
    // The focus far from her (nobody plays: the camera): none; near again: all.
    GIANT_CHECK(f.run("set_limbs", {{"most", 512}, {"within", 50.0}}).ok);
    f.state.camera.position = {30.0, 10.0, 400.0};
    f.frame();
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.limbs.stats().too_far == 1);
    f.state.camera.position = {30.0, 10.0, 60.0};
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == st.bodies && f.limbs.stats().too_far == 0);
    GIANT_CHECK(f.run("set_limbs", {{"within", 150.0}, {"least_radius", 2.0}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies > 0 && f.limbs.stats().bodies < st.bodies); // (only the thick ones)
    GIANT_CHECK(f.run("set_limbs", {{"least_radius", 0.1}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == st.bodies);
    // Hidden: gone. Shown and shrunk to a person: none again.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", false}}).ok);
    f.frames(0.1);
    GIANT_CHECK(f.limbs.stats().bodies == 0);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", true}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == st.bodies);
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 1.0f, 0.0).empty());
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.limbs.stats().giants == 0);
    // Simulation stopped: nothing of hers is left behind.
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().bodies == st.bodies);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.limbs.bodies_of(id) == 0);
}

GIANT_TEST("limbs: bodies are made again as she grows, a few a frame, and the hand she has out has none") {
    Fixture f;
    const world::EntityId id = f.figure();
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    // (As above: a slow build's hull shapes take more frames, its capsules standing in and made
    // first.)
    f.frames(1.5);
    const u32 all = f.limbs.stats().bodies;
    const u64 made = f.limbs.stats().made;
    GIANT_CHECK(all >= 12 && made >= all && f.limbs.stats().waiting == 0);
    // Growing a little: not made again (under a twentieth).
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.5f, 0.0).empty());
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().made == made && f.limbs.stats().bodies == all);
    const double before = f.under(0.0, 0.0, 200.0)->point.y;
    // Growing to twice that over two seconds: made again as she goes, never more than 24 a frame, never fewer bodies.
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 40.0f, 2.0).empty());
    u64 last = made;
    for (int i = 0; i < 180; ++i) {
        f.frame();
        const LimbState::Stats st = f.limbs.stats();
        GIANT_CHECK(st.made - last <= k_limbs_a_frame && st.bodies == all);
        last = st.made;
    }
    GIANT_CHECK(last > made && f.limbs.stats().waiting == 0);
    const double after = f.under(0.0, 0.0, 200.0)->point.y;
    GIANT_CHECK(after > before * 1.8 && after < before * 2.2);
    // A hand out: once its palm is solid that hand and its fingers have no bodies (the palm stands
    // for them); while it is still on its way down they have.
    GIANT_CHECK(f.run("offer_hand", {{"id", id}, {"to", {-8.0, 0.0, 18.0}}, {"seconds", 1.0}}).ok);
    f.frames(0.5);
    GIANT_CHECK(f.hands.find(id) != nullptr && !f.hands.find(id)->palm_made && f.limbs.stats().bodies == all);
    f.frames(1.0);
    GIANT_CHECK(f.hands.find(id)->palm_made && f.limbs.stats().bodies == all - 3);
    GIANT_CHECK(f.run("withdraw_hand", {{"id", id}}).ok);
    f.frames(1.0);
    GIANT_CHECK(f.limbs.stats().bodies == all);
}

GIANT_TEST("limbs: the player is kept out of her leg, climbs it, stands on her arm and is carried as she moves") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    // Dropped onto her left arm (held out level, 36 m up): they stand on it, and it is hers.
    f.start_play({60.0, 1.7, 0.0});
    GIANT_CHECK(f.play.put_at({12.0, 37.5, 0.0}));
    f.frames(1.0);
    sim::CharacterState p = f.player();
    GIANT_CHECK(p.on_ground && p.position.y > 36.0 && p.position.y < 39.0 && f.limbs.owner(p.ground) == id);
    // She is moved a metre and a half a second: they go with her.
    for (int i = 1; i <= 120; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {0.025 * i, 0.0, 0.0}}}).ok);
        f.frame();
    }
    f.frames(0.2);
    p = f.player();
    GIANT_CHECK(p.on_ground && f.limbs.owner(p.ground) == id && std::fabs(p.position.x - 15.0) < 0.5 && p.position.y > 36.0);
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {0.0, 0.0, 0.0}}}).ok);
    f.frames(0.2);
    // On the ground before her right leg (at x = -2.5), walking at it without climbing: stopped at its side.
    f.start_play({-2.5, 1.7, 12.0});
    PlayerInput walk;
    walk.forward = 1.0f;
    walk.climb = false;
    f.play.look(0.0f, 0.0f);
    f.play.set_input(walk);
    f.frames(4.0);
    p = f.player();
    GIANT_CHECK(p.position.z > 1.0 && p.position.z < 6.0 && p.position.y < 0.5);
    // From behind her, climbing: up her leg from the ankle.
    GIANT_CHECK(f.play.put_at({-2.5, 0.0, -12.0}));
    f.play.look(180.0f, 0.0f);
    walk.climb = true;
    f.play.set_input(walk);
    f.frames(10.0);
    p = f.player();
    // (Past her knee, 12.5 m up, onto her thigh: no groove between the two to fall into.)
    GIANT_CHECK(p.climbing && f.limbs.owner(p.wall) == id && p.position.y > 13.0);
    const ai::CommandResult who = f.run("get_player");
    GIANT_CHECK(who.ok && who.value["wall"] == id);
}

GIANT_TEST("limbs: the player standing on her or climbing her stays on as she grows") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    f.start_play({60.0, 1.7, 0.0});
    // Standing on her arm, 12 m out from her middle; she grows to twice her size in four seconds.
    GIANT_CHECK(f.play.put_at({12.0, 37.5, 0.0}));
    f.frames(1.0);
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 50.0f, 4.0).empty());
    f.frames(5.0);
    sim::CharacterState p = f.player();
    GIANT_CHECK(p.on_ground && f.limbs.owner(p.ground) == id && p.position.y > 70.0);
    // Climbing her calf from behind as she grows back.
    GIANT_CHECK(f.play.put_at({-5.0, 0.0, -20.0}));
    PlayerInput walk;
    walk.forward = 1.0f;
    f.play.look(180.0f, 0.0f);
    f.play.set_input(walk);
    f.frames(6.0);
    p = f.player();
    GIANT_CHECK(p.climbing && f.limbs.owner(p.wall) == id);
    const double low = p.position.y;
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 80.0f, 4.0).empty());
    f.frames(5.0);
    p = f.player();
    GIANT_CHECK(p.climbing && f.limbs.owner(p.wall) == id && p.position.y > low + 5.0);
}

GIANT_TEST("limbs: a crowd of people costs no bodies; one climbed on while she plays a clip holds the climber; fallen, her limbs go") {
    Fixture f;
    for (int i = 0; i < 40; ++i) f.figure(3.0 * i, 20.0);
    f.simulate();
    f.frames(0.2);
    GIANT_CHECK(f.limbs.stats().giants == 0 && f.limbs.stats().bodies == 0 && f.physics.world().size() == 1);
    // One of them grown, and climbed on as she plays a clip (her whole body rises and sinks with it).
    const world::EntityId id = f.figure(0.0, 0.0);
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    f.frames(0.1);
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    GIANT_CHECK(f.limbs.stats().giants == 1);
    f.start_play({60.0, 1.7, 0.0});
    GIANT_CHECK(f.play.put_at({-2.5, 0.0, -12.0}));
    PlayerInput walk;
    walk.forward = 1.0f;
    f.play.look(180.0f, 0.0f);
    f.play.set_input(walk);
    f.frames(4.0);
    GIANT_CHECK(f.player().climbing);
    // Holding still on her shin: no faster than her clip moves it, never thrown aside.
    f.play.set_input({});
    double fastest = 0.0;
    for (int i = 0; i < 240; ++i) {
        f.frame();
        const sim::CharacterState p = f.player();
        fastest = std::max(fastest, static_cast<double>(length(p.velocity)));
        GIANT_CHECK(std::fabs(p.position.x + 2.5) < 1.0);
    }
    GIANT_CHECK(f.player().climbing && fastest < 20.0);
    // She falls (a pose held from outside, as a ragdoll's is): her limbs are her bones' business now.
    GIANT_CHECK(f.animation.hold_pose(f.state.scene, f.meshes, id).empty());
    f.frame();
    GIANT_CHECK(f.limbs.stats().bodies == 0 && f.limbs.bodies_of(id) == 0);
}

GIANT_TEST("limbs: a limb turning slowly is followed all the way round, and a pose that snaps is met at once") {
    Fixture f;
    const world::EntityId id = f.figure();
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    // A point nine tenths of the way along her left upper arm, as the pose shown has it, and what
    // a ray from above meets there: her, within the arm's thickness of the bone.
    const auto on_arm = [&]() {
        const AnimationState::Animated* a = f.animation.find(id);
        const world::Entity* e = f.state.scene.find(id);
        GIANT_CHECK(a != nullptr && e != nullptr && a->posed);
        if (a == nullptr || e == nullptr) return false;
        world::Transform root = e->transform;
        root.scale = root.scale * 25.0f;
        const auto& names = a->skinned->skeleton.names;
        DVec3 shoulder{}, elbow{};
        for (usize j = 0; j < names.size(); ++j) {
            const Vec3 at{a->model[j].at(0, 3), a->model[j].at(1, 3), a->model[j].at(2, 3)};
            if (names[j] == "LeftArm") shoulder = pose::place(root, at);
            if (names[j] == "LeftForeArm") elbow = pose::place(root, at);
        }
        const DVec3 q = shoulder + (elbow - shoulder) * 0.9;
        const auto hit = f.under(q.x, q.z, q.y + 30.0);
        return hit && f.limbs.owner(hit->body) == id && std::fabs(hit->point.y - q.y) < 2.5;
    };
    GIANT_CHECK(on_arm());
    // Turned a degree and a half a second, a fortieth of a degree a frame, through sixty degrees.
    for (int i = 1; i <= 2400; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"rotation", {{"yaw", 0.025 * i}}}}).ok);
        f.frame();
    }
    f.frames(0.1);
    GIANT_CHECK(on_arm());
    // Her arm raised sixty degrees at once (another clip): its bodies are there a frame or two later.
    GIANT_CHECK(f.run("set_animation", {{"id", id}, {"clip", "raise"}}).ok);
    f.frames(0.2);
    GIANT_CHECK(on_arm());
}

GIANT_TEST("limbs: her foot is a hull as flat as her sole and her instep: the player stands on it to the toes and climbs onto it") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    // Her left foot's box runs from her heel (z = 0) to her toes (z = 3.75), its top 2.25 m up, x 1.5 to 3.5:
    // straight down onto it before her shin, to the toe tip and side to side, the top is met flat (a
    // capsule's would fall away round its end and sides), and it is hers.
    for (const double z : {2.7, 3.6}) {
        for (const double x : {1.7, 2.5, 3.3}) {
            const auto hit = f.under(x, z, 10.0);
            GIANT_CHECK(hit.has_value() && f.limbs.owner(hit->body) == id && std::fabs(hit->point.y - 2.25) < 0.1);
        }
    }
    // Past its toes, nothing of her: the ground.
    const auto past = f.under(2.5, 4.3, 10.0);
    GIANT_CHECK(past.has_value() && f.limbs.owner(past->body) == 0);
    // Put on its toes, the player stands there.
    f.start_play({60.0, 1.7, 0.0});
    GIANT_CHECK(f.play.put_at({2.5, 3.0, 3.3}));
    f.frames(1.0);
    sim::CharacterState p = f.player();
    GIANT_CHECK(p.on_ground && f.limbs.owner(p.ground) == id && p.position.y > 2.1 && p.position.y < 2.6);
    // From before her toes, walking at them climbing: up the toes and onto her foot, standing on it.
    GIANT_CHECK(f.play.put_at({2.5, 0.0, 8.0}));
    f.frames(0.5);
    PlayerInput walk;
    walk.forward = 1.0f;
    walk.climb = true;
    f.play.look(0.0f, 0.0f);
    f.play.set_input(walk);
    bool stood = false;
    for (int i = 0; i < 600 && !stood; ++i) {
        f.frame();
        p = f.player();
        stood = p.on_ground && !p.climbing && f.limbs.owner(p.ground) == id && p.position.y > 2.1;
    }
    GIANT_CHECK(stood);
}

GIANT_TEST("limbs: her bones' hulls stand for their capsules, a twist joint's too; made again as she grows, where her skin is") {
    // The person with a twist joint along her left shin (its skin weighted two fifths to the shin):
    // the shin's hull holds it, so it gets no body of its own; every capsule has a hull standing for it.
    std::vector<geometry::testing::PersonJoint> joints(std::begin(geometry::testing::k_person), std::end(geometry::testing::k_person));
    joints.push_back({"LeftLegTwist", 8, {0.1f, 0.28f, 0.0f}, {0.1f, 0.05f, 0.0f}, 0.05f, 8});
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "giant_limb_tests" / "twisted.glb";
    std::filesystem::create_directories(path.parent_path());
    const std::vector<u8> bytes = geometry::testing::skinned_figure(joints.data(), joints.size());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    Fixture f;
    f.file = path.generic_string();
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.3);
    const MeshLibrary::Mesh* mesh = f.meshes.find_normalized(f.file);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr);
    if (mesh == nullptr || mesh->skinned == nullptr) return;
    const usize hulls = mesh->skinned->hulls.size();
    GIANT_CHECK(hulls + 1 == mesh->skinned->capsules.size()); // (a hull a bone, the twist joint's in the shin's)
    GIANT_CHECK(f.limbs.stats().waiting == 0 && f.limbs.bodies_of(id) == hulls);
    // Her left shin's front, from above at its middle: her skin, 0.055 m out from the bone (1.4 m at 25x).
    const auto shin = [&](float size) {
        return f.physics.world().raycast({0.1 * size, 0.3 * size, 2.0 * size}, {0.0f, 0.0f, -1.0f}, 4.0 * size);
    };
    std::optional<sim::RayHit> hit = shin(25.0f);
    GIANT_CHECK(hit && f.limbs.owner(hit->body) == id && std::fabs(hit->point.z - 0.055 * 25.0) < 0.1);
    // Grown to 40 times: made again (scaled), where her skin is now.
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 40.0f, 0.0).empty());
    f.frames(0.3);
    GIANT_CHECK(f.limbs.stats().waiting == 0 && f.limbs.bodies_of(id) == hulls);
    hit = shin(40.0f);
    GIANT_CHECK(hit && f.limbs.owner(hit->body) == id && std::fabs(hit->point.z - 0.055 * 40.0) < 0.15);
}

GIANT_TEST("limbs: a giant walked into a breakable wall knocks pieces out by her limbs; her sweeps and blows are told") {
    Fixture f;
    // A wall of 1 m blocks, 12 wide and 20 high, across her way at x = 14 (strength 2,000 N s each).
    Json blocks = Json::array();
    for (int y = 0; y < 20; ++y) {
        for (int z = -6; z < 6; ++z) {
            blocks.push_back({{"shape", "cube"}, {"position", {0.0, 0.5 + y, 0.5 + z}}, {"scale", {1.0, 1.0, 1.0}}});
        }
    }
    GIANT_CHECK(f.run("create_kit", {{"name", "wall"}, {"pieces", blocks}}).ok);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "wall"}, {"breakable", true}, {"strength", 2000}}).ok);
    const world::EntityId wall =
        f.run("create_entity", {{"kit", "wall"}, {"shape", "kit"}, {"position", {14.0, 0.0, 0.0}}}).value["id"];
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 10.0f, 0.0).empty());
    f.frames(1.5);
    GIANT_CHECK(f.limbs.stats().bodies > 0);
    // Standing still: her sweeps are there, with no speed, and nothing struck.
    GIANT_CHECK(!f.limbs.sweeps().empty());
    for (const LimbSweep& s : f.limbs.sweeps()) {
        GIANT_CHECK(s.giant == id && s.mass > 0.0f && s.radius > 0.0f);
        GIANT_CHECK(s.velocity.x == 0.0f && s.velocity.y == 0.0f && s.velocity.z == 0.0f);
    }
    GIANT_CHECK(f.physics.bodies().stats().broken_kits == 0);
    (void)f.physics.take_blows();
    // Walked at 6 m/s toward it and through.
    bool moving = false, told = false;
    for (int i = 0; i < 300; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {0.1 * (i + 1), 0.0, 0.0}}}).ok);
        f.frame();
        for (const LimbSweep& s : f.limbs.sweeps()) moving = moving || s.velocity.x > 5.0f;
        for (const PhysicsState::Blow& b : f.physics.take_blows()) {
            told = told || (b.kind == PhysicsState::BlowKind::limb && b.from == id && b.impulse > 0.0f);
        }
    }
    GIANT_CHECK(moving && told);
    GIANT_CHECK(f.physics.bodies().stats().broken_kits == 1 && f.physics.bodies().stats().loose_pieces + f.physics.bodies().stats().rubble > 10);
    (void)wall;
    // A blow worked out for a prop met head on: her mass times her speed.
    LimbSweep s;
    s.mass = 100.0f;
    s.velocity = {3.0f, 0.0f, 4.0f};
    LimbBlow b = limb_blow(s, {0.0, 0.0, 0.0}, {});
    GIANT_CHECK(std::fabs(b.blow - 500.0f) < 1e-3f && std::fabs(b.direction.z - 0.8f) < 1e-5f);
    // Against a surface facing her (normal -x): only the closing part counts; moving away, none.
    b = limb_blow(s, {0.0, 0.0, 0.0}, {-1.0f, 0.0f, 0.0f});
    GIANT_CHECK(std::fabs(b.blow - 300.0f) < 1e-3f);
    b = limb_blow(s, {0.0, 0.0, 0.0}, {1.0f, 0.0f, 0.0f});
    GIANT_CHECK(b.blow == 0.0f);
    s.velocity = {NAN, 0.0f, 0.0f};
    GIANT_CHECK(limb_blow(s, {0.0, 0.0, 0.0}, {}).blow == 0.0f);
}
