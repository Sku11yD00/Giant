// Hands: a character reaching down and laying a hand palm up where asked,
// its palm solid; a giant picking the player up, carrying them as it moves
// and grows, and putting them down; what lets a hand go.
#include "../src/animation_state.h"
#include "../src/editor_commands.h"
#include "../src/growth_state.h"
#include "../src/hand_state.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"
#include "gltf_test_files.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

std::string reacher_file() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_hand_tests";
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
    EditorState state;
    std::string file = reacher_file();
    Fixture() {
        state.meshes = &meshes;
        state.animation = &animation;
        state.physics = &physics;
        state.play = &play;
        state.growth = &growth;
        state.hands = &hands;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_hand_commands(commands, state);
        // A floor, 400 m square.
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId reacher(double x = 0.0, double z = 0.0) {
        const ai::CommandResult r = run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}});
        GIANT_CHECK(r.ok);
        const world::EntityId id = r.ok ? r.value["id"].get<world::EntityId>() : 0;
        GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
        return id;
    }
    HandState::Around around() { return {state.scene, physics, animation, meshes, &growth, nullptr, &play}; }
    // A frame as main runs one.
    void frame(double seconds = k_frame) {
        const world::SceneChanges changes = state.scene.take_changes();
        const bool playing = play.before_step(state.scene, state.camera, state.scene_generation, seconds);
        physics.update(state.scene, changes, seconds);
        if (playing) play.after_step(state.camera, seconds);
        growth.place(state.scene, {&physics.poses()}, nullptr);
        hands.update(around(), seconds);
        animation.update(state.scene, meshes, changes, seconds);
        hands.follow(around(), seconds);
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
        for (int i = 0; i < 120 && play.waiting_for_ground(); ++i) frame();
        frames(0.5);
        GIANT_CHECK(play.playing() && !play.waiting_for_ground());
    }
    DVec3 player() {
        const auto p = play.player();
        GIANT_CHECK(p.has_value());
        return p ? p->position : DVec3{};
    }
    // What a ray straight down at (x, z) from `from` up meets first: its height (NaN: nothing).
    double under(double x, double z, double from) {
        const auto hit = physics.world().raycast({x, from, z}, {0.0f, -1.0f, 0.0f}, from + 10.0);
        return hit ? hit->point.y : std::nan("");
    }
    // A joint of the pose shown, in the world (the entity unturned, at `size`).
    DVec3 joint(world::EntityId id, const char* name, float size = 1.0f) {
        const AnimationState::Animated* a = animation.find(id);
        const world::Entity* e = state.scene.find(id);
        GIANT_CHECK(a != nullptr && e != nullptr);
        if (a == nullptr || e == nullptr) return {};
        const auto& names = a->skinned->skeleton.names;
        for (usize j = 0; j < names.size(); ++j) {
            if (names[j] != name) continue;
            const Mat4& m = a->model[j];
            return e->transform.position + DVec3{static_cast<double>(m.at(0, 3) * size), static_cast<double>(m.at(1, 3) * size),
                                                 static_cast<double>(m.at(2, 3) * size)};
        }
        GIANT_CHECK(false);
        return {};
    }
};

double apart(const DVec3& a, const DVec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

std::string text_of(const ai::CommandResult& r) { return r.ok ? std::string() : r.error; }

} // namespace

GIANT_TEST("hands: a hand is laid palm up on the ground where asked, its feet where they stood, its palm solid; and taken back") {
    Fixture f;
    const world::EntityId id = f.reacher();
    f.frame();
    // Not simulating, no such entity, something with no skeleton: refused.
    GIANT_CHECK(text_of(f.run("offer_hand", {{"id", id}, {"to", {-0.3, 0.0, 0.5}}})).find("not simulating") != std::string::npos);
    f.simulate();
    GIANT_CHECK(!f.run("offer_hand", {{"id", 999999}, {"to", {-0.3, 0.0, 0.5}}}).ok);
    const ai::CommandResult cube = f.run("create_entity", {{"shape", "cube"}, {"position", {30, 0.5, 0}}});
    GIANT_CHECK(cube.ok && !f.run("offer_hand", {{"id", cube.value["id"]}, {"to", {30.0, 0.0, 0.5}}}).ok);
    GIANT_CHECK(text_of(f.run("offer_hand", {{"id", id}})).find("nobody plays") != std::string::npos);
    GIANT_CHECK(text_of(f.run("offer_hand", {{"id", id}, {"to", "you"}})).find("`to`") != std::string::npos);
    // Out of reach: says how far it reaches.
    const std::string beyond = text_of(f.run("offer_hand", {{"id", id}, {"to", {0.0, 0.0, 5.0}}}));
    GIANT_CHECK(beyond.find("out of reach") != std::string::npos && f.hands.hands().empty());
    GIANT_CHECK(!f.animation.reaches(id));
    const DVec3 left_foot = f.joint(id, "LeftFoot");
    const DVec3 right_foot = f.joint(id, "RightFoot");
    // On its right (-x), before it: its right hand goes.
    ai::CommandResult r = f.run("offer_hand", {{"id", id}, {"to", {-0.3, 0.0, 0.5}}, {"seconds", 0.5}});
    GIANT_CHECK(r.ok && r.value["hand"] == "right" && r.value["stage"] == "reaching" && r.value["carrying"] == false);
    GIANT_CHECK(r.value["reach"].get<double>() > 0.5 && r.value["reach"].get<double>() < 1.2);
    GIANT_CHECK(f.animation.reaches(id));
    // Half way: its palm is not solid yet.
    f.frames(0.25);
    GIANT_CHECK(f.hands.find(id) != nullptr && !f.hands.find(id)->palm_made);
    f.frames(0.5);
    r = f.run("get_hands");
    GIANT_CHECK(r.ok && r.value["hands"].size() == 1 && r.value["max"] == 16);
    const Json hand = r.value["hands"][0];
    GIANT_CHECK(hand["stage"] == "offered" && hand["short_by"].get<double>() < 0.01 && hand.contains("palm"));
    // Its wrist where asked (half its hand's thickness up), its feet where they stood, its hips let down.
    const DVec3 wrist = f.joint(id, "RightHand");
    GIANT_CHECK(std::fabs(wrist.x + 0.3) < 0.01 && std::fabs(wrist.z - 0.5) < 0.01 && wrist.y > 0.0 && wrist.y < 0.03);
    GIANT_CHECK(apart(f.joint(id, "LeftFoot"), left_foot) < 0.01 && apart(f.joint(id, "RightFoot"), right_foot) < 0.01);
    GIANT_CHECK(f.joint(id, "Hips").y < 0.9);
    // Its fingers point away from it, and its palm lies level: something to stand on, there.
    const DVec3 index = f.joint(id, "RightHandIndex1");
    GIANT_CHECK(index.z > wrist.z + 0.03 && std::fabs(index.y - wrist.y) < 0.01);
    const DVec3 palm{hand["palm"]["at"][0].get<double>(), hand["palm"]["at"][1].get<double>(), hand["palm"]["at"][2].get<double>()};
    GIANT_CHECK(std::fabs(palm.x - wrist.x) < 0.1 && palm.z > wrist.z && palm.y > wrist.y);
    f.frames(0.1); // (the body is where it was sent a step later)
    GIANT_CHECK(std::fabs(f.under(palm.x, palm.z, 1.0) - palm.y) < 0.005);
    // Nobody plays: nobody to pick up. The other hand, while this one lies there: refused.
    GIANT_CHECK(text_of(f.run("pick_up", {{"id", id}})).find("nobody plays") != std::string::npos);
    GIANT_CHECK(text_of(f.run("offer_hand", {{"id", id}, {"to", {-0.3, 0.0, 0.5}}, {"hand", "left"}})).find("other hand") !=
                std::string::npos);
    GIANT_CHECK(!f.run("put_down", {{"id", id}}).ok); // (not lifted)
    // Told again: the same hand goes to the new place.
    r = f.run("offer_hand", {{"id", id}, {"to", {-0.2, 0.0, 0.6}}});
    GIANT_CHECK(r.ok && r.value["stage"] == "reaching" && r.value["seconds"].get<double>() == 0.5);
    f.frames(0.7);
    DVec3 moved = f.joint(id, "RightHand");
    GIANT_CHECK(std::fabs(moved.x + 0.2) < 0.01 && std::fabs(moved.z - 0.6) < 0.01);
    // A place on its other side, no hand named: the hand it reaches with crosses over.
    r = f.run("offer_hand", {{"id", id}, {"to", {0.05, 0.0, 0.5}}});
    GIANT_CHECK(r.ok && r.value["hand"] == "right");
    f.frames(0.7);
    moved = f.joint(id, "RightHand");
    GIANT_CHECK(std::fabs(moved.x - 0.05) < 0.01 && std::fabs(moved.z - 0.5) < 0.01);
    // A place that is none (past what the schema's own check would take, were it made): refused.
    GIANT_CHECK(text_of(f.run("offer_hand", {{"id", id}, {"to", {1e300, 0.0, 0.0}}})).find("no place") != std::string::npos);
    const DVec3 lies = f.hands.find(id)->palm_at;
    GIANT_CHECK(f.hands.find(id)->palm_made && std::fabs(f.under(lies.x, lies.z, 1.0) - lies.y) < 0.005);
    // The game's time standing still: nothing moves (its hand as far back as it was, however many frames).
    r = f.run("withdraw_hand", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["stage"] == "withdrawing");
    f.frames(0.1);
    const DVec3 part_way = f.joint(id, "RightHand");
    GIANT_CHECK(part_way.y > moved.y + 0.01);
    for (int i = 0; i < 60; ++i) f.frame(0.0);
    GIANT_CHECK(f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::withdrawing);
    GIANT_CHECK(apart(f.joint(id, "RightHand"), part_way) < 1e-6);
    // Taken back: its palm solid no more at once (only the floor where it lay), then the pose its clips give, and no hand.
    GIANT_CHECK(std::fabs(f.under(lies.x, lies.z, 1.0)) < 0.005);
    f.frames(0.7);
    GIANT_CHECK(f.hands.hands().empty() && !f.animation.reaches(id));
    GIANT_CHECK(f.run("get_hands").value["hands"].empty());
    f.frame();
    GIANT_CHECK(std::fabs(f.joint(id, "RightHand").y - 1.45) < 0.01 && std::fabs(f.joint(id, "Hips").y - 1.0) < 0.01);
    GIANT_CHECK(!f.run("withdraw_hand", {{"id", id}}).ok);
    // One with nothing to play reaches all the same, and stands at rest again after.
    const world::EntityId still = f.reacher(10.0);
    GIANT_CHECK(f.run("set_animation", {{"id", still}, {"clip", ""}}).ok);
    f.frames(0.1);
    GIANT_CHECK(f.animation.find(still) == nullptr);
    GIANT_CHECK(f.run("offer_hand", {{"id", still}, {"to", {10.3, 0.0, 0.5}}, {"seconds", 0.2}}).ok);
    f.frames(0.4);
    GIANT_CHECK(f.animation.find(still) != nullptr && f.hands.find(still)->side == 0);
    GIANT_CHECK(std::fabs(f.joint(still, "LeftHand").x - 10.3) < 0.01);
    GIANT_CHECK(f.run("withdraw_hand", {{"id", still}}).ok);
    f.frames(0.4);
    GIANT_CHECK(f.hands.hands().empty() && f.animation.find(still) == nullptr);
    // Hidden while the game's time stands still: let go all the same.
    GIANT_CHECK(f.run("offer_hand", {{"id", still}, {"to", {10.3, 0.0, 0.5}}, {"seconds", 0.2}}).ok);
    f.frames(0.4);
    GIANT_CHECK(f.hands.find(still) != nullptr && f.hands.find(still)->palm_made);
    const sim::BodyId gone = f.hands.find(still)->palm;
    GIANT_CHECK(f.run("set_entity", {{"id", still}, {"visible", false}}).ok);
    f.frame(0.0);
    f.frame(0.0);
    GIANT_CHECK(f.hands.hands().empty() && !f.physics.world().contains(gone));
    // Stopping the simulation lets every hand go.
    GIANT_CHECK(f.run("offer_hand", {{"id", id}, {"to", {-0.3, 0.0, 0.5}}, {"seconds", 0.2}}).ok);
    f.frames(0.4);
    GIANT_CHECK(f.hands.find(id) != nullptr && f.hands.find(id)->palm_made);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(f.hands.hands().empty() && !f.animation.reaches(id));
}

GIANT_TEST("hands: a person's hand is too small to carry the player and says so") {
    Fixture f;
    const world::EntityId id = f.reacher();
    f.simulate();
    f.start_play({-0.3, 1.7, 0.9});
    ai::CommandResult r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["stage"] == "reaching" && r.value["taking"] == true);
    f.frames(2.5);
    r = f.run("get_hands");
    GIANT_CHECK(r.ok && r.value["hands"].size() == 1);
    const Json hand = r.value["hands"][0];
    GIANT_CHECK(hand["stage"] == "offered" && hand["carrying"] == false && hand["taking"] == false);
    GIANT_CHECK(hand.value("why", std::string()).find("too small") != std::string::npos);
    GIANT_CHECK(f.play.carrier() == sim::k_no_body);
    // Asked again: the same answer, at once.
    GIANT_CHECK(text_of(f.run("pick_up", {{"id", id}})).find("too small") != std::string::npos);
}

GIANT_TEST("hands: a giant picks the player up, carries them as it moves and grows, and puts them down") {
    Fixture f;
    const world::EntityId id = f.reacher();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.1);
    // The player stands before it, a little to its right.
    f.start_play({-4.0, 1.7, 12.0});
    const DVec3 stood = f.player();
    GIANT_CHECK(std::fabs(stood.y) < 0.05);
    // Its hand laid by them: its fingertips just short of where they stand.
    ai::CommandResult r = f.run("offer_hand", {{"id", id}, {"seconds", 0.5}});
    GIANT_CHECK(r.ok && r.value["hand"] == "right" && r.value["size"].get<double>() == 20.0);
    f.frames(0.8);
    const HandState::Hand* h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->stage == HandState::Stage::offered && h->palm_made && h->short_by < 0.2f);
    GIANT_CHECK(h->palm_wide > 1.0f && h->palm_long > 3.0f);
    const double beside = std::hypot(stood.x - h->palm_at.x, stood.z - h->palm_at.z);
    GIANT_CHECK(beside > 0.5 * static_cast<double>(h->palm_long) && beside < static_cast<double>(h->palm_long) + 1.5);
    GIANT_CHECK(apart(f.player(), stood) < 0.05); // (not pushed about by it)
    // Picked up: lifted onto its palm over half a second, then up before its chest.
    r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["taking"] == true && r.value["carrying"] == false);
    f.frames(0.3);
    GIANT_CHECK(f.hands.find(id)->taking && f.player().y > 0.05);
    f.frames(0.4);
    h = f.hands.find(id);
    GIANT_CHECK(h->carrying && !h->taking && h->stage == HandState::Stage::lifting);
    GIANT_CHECK(f.play.carrier() == h->palm && h->palm != sim::k_no_body);
    f.frames(1.0);
    h = f.hands.find(id);
    GIANT_CHECK(h->stage == HandState::Stage::holding && h->carrying);
    DVec3 on = f.player();
    GIANT_CHECK(on.y > 20.0 && on.y < 28.0);              // before its chest (its shoulders 29 m up)
    GIANT_CHECK(std::fabs(on.x) < 4.0 && on.z > 2.0 && on.z < 10.0); // before it, not out where it lay
    GIANT_CHECK(apart(on, h->palm_at) < 0.3);
    GIANT_CHECK(f.run("get_hands").value["hands"][0]["carrying"] == true);
    // Its hand cannot be taken back, or offered elsewhere, while it holds them.
    GIANT_CHECK(text_of(f.run("withdraw_hand", {{"id", id}})).find("put_down") != std::string::npos);
    GIANT_CHECK(!f.run("offer_hand", {{"id", id}, {"to", {0.0, 0.0, 8.0}}}).ok);
    // It moves: they ride.
    for (int i = 0; i < 60; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {0.5 * (i + 1), 0.0, 0.0}}}).ok);
        f.frame();
    }
    f.frames(0.2);
    h = f.hands.find(id);
    GIANT_CHECK(h->carrying && std::fabs(f.player().x - on.x - 30.0) < 0.5 && apart(f.player(), h->palm_at) < 0.3);
    // It grows half as big again: they ride higher, on a palm made again at its new size.
    const sim::BodyId small_palm = h->palm;
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 30.0f, 1.0).empty());
    f.frames(1.5);
    h = f.hands.find(id);
    GIANT_CHECK(h->carrying && h->palm != small_palm && f.play.carrier() == h->palm);
    GIANT_CHECK(f.player().y > on.y * 1.4 && h->palm_long > 5.0f);
    GIANT_CHECK(!f.physics.world().contains(small_palm));
    // Put down: where it was offered is far behind, so on the ground before it; they stand on its palm, free.
    r = f.run("put_down", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["stage"] == "lowering" && r.value["carrying"] == true);
    GIANT_CHECK(std::fabs(r.value["to"][0].get<double>() - 30.0) < 12.0 && r.value["to"][2].get<double>() > 5.0);
    f.frames(0.7);
    h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->stage == HandState::Stage::offered && !h->carrying);
    GIANT_CHECK(f.play.carrier() == sim::k_no_body);
    const DVec3 down = f.player();
    GIANT_CHECK(down.y > 0.2 && down.y < 2.0 && down.z > 5.0); // on its palm (0.7 m thick at this size)
    // They do not step off: it waits four seconds, then takes its hand back, and they drop to the ground.
    f.frames(3.0);
    GIANT_CHECK(f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::offered);
    f.frames(2.5);
    GIANT_CHECK(f.hands.hands().empty());
    f.frames(1.0);
    GIANT_CHECK(std::fabs(f.player().y) < 0.05);
}

GIANT_TEST("hands: the player stood on an offered palm is taken at once; a hidden giant lets them go") {
    Fixture f;
    const world::EntityId id = f.reacher();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.1);
    GIANT_CHECK(f.run("offer_hand", {{"id", id}, {"to", {-5.0, 0.0, 12.0}}, {"seconds", 0.3}}).ok);
    f.frames(0.6);
    const HandState::Hand* h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->palm_made);
    // The player put down on its palm from above.
    f.start_play({h->palm_at.x, h->palm_at.y + 1.8, h->palm_at.z});
    const auto p = f.play.player();
    GIANT_CHECK(p && p->ground == h->palm && std::fabs(p->position.y - h->palm_at.y) < 0.05);
    ai::CommandResult r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["carrying"] == true && r.value["stage"] == "lifting");
    // Put down where told, and the hand left there (`withdraw` false).
    f.frames(0.6);
    GIANT_CHECK(text_of(f.run("put_down", {{"id", id}, {"at", {0.0, 0.0, 90.0}}})).find("out of reach") != std::string::npos);
    r = f.run("put_down", {{"id", id}, {"at", {-4.0, 0.0, 11.0}}, {"withdraw", false}});
    GIANT_CHECK(r.ok);
    f.frames(0.6);
    GIANT_CHECK(f.play.carrier() == sim::k_no_body && std::fabs(f.player().x + 4.0) < 4.0);
    f.frames(5.0);
    GIANT_CHECK(f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::offered);
    // Taken up again from where they stand on it, lifted; then the giant is hidden: let go there, to fall.
    r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["carrying"] == true);
    f.frames(0.6);
    const double held = f.player().y;
    GIANT_CHECK(held > 20.0 && f.play.carrier() != sim::k_no_body);
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", false}}).ok);
    f.frames(0.1);
    GIANT_CHECK(f.hands.hands().empty() && f.play.carrier() == sim::k_no_body);
    f.frames(4.0);
    GIANT_CHECK(std::fabs(f.player().y) < 0.05);
    // Play stopped while held: the hand holds nobody, and can be taken back.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", true}}).ok);
    f.frames(0.1);
    r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok);
    f.frames(8.0); // (its moves take six seconds at this size)
    for (int i = 0; i < 600 && !f.hands.find(id)->carrying; ++i) f.frame();
    GIANT_CHECK(f.hands.find(id)->carrying);
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.frames(0.1);
    GIANT_CHECK(f.hands.find(id) != nullptr && !f.hands.find(id)->carrying);
    GIANT_CHECK(f.run("withdraw_hand", {{"id", id}}).ok);
}

GIANT_TEST("hands: a player who goes elsewhere while being lifted onto a palm is let go there") {
    Fixture f;
    const world::EntityId id = f.reacher();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 25.0f, 0.0).empty());
    f.frames(0.1);
    GIANT_CHECK(f.run("offer_hand", {{"id", id}, {"to", {-5.0, 0.0, 12.0}}, {"seconds", 0.3}}).ok);
    f.frames(0.6);
    const HandState::Hand* h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->palm_made);
    // Beside its palm, on the ground: the lift takes half a second at least.
    f.start_play({h->palm_at.x + 0.5 * static_cast<double>(h->palm_wide) + 0.8, 0.0, h->palm_at.z});
    GIANT_CHECK(f.run("pick_up", {{"id", id}}).ok);
    f.frame();
    f.frame();
    h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->taking);
    GIANT_CHECK(f.play.put_at({40.0, 0.0, -30.0}));
    f.frames(1.0);
    h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && !h->taking && !h->carrying && h->why.find("elsewhere") != std::string::npos);
    GIANT_CHECK(f.play.carrier() == sim::k_no_body && std::fabs(f.player().x - 40.0) < 0.5 && std::fabs(f.player().z + 30.0) < 0.5);
}

GIANT_TEST("hands: a giant turned and standing elsewhere lays its hand where asked; frames of two steps carry no further") {
    Fixture f;
    const world::EntityId id = f.reacher(50.0, -20.0);
    // Facing +x (a quarter turn about +y).
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"rotation", {{"yaw", 90.0}}}}).ok);
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.1);
    // Before it (+x of it), a little to its right (-z... its right is toward -z's other side: +z).
    ai::CommandResult r = f.run("offer_hand", {{"id", id}, {"to", {62.0, 0.0, -16.0}}, {"seconds", 0.3}});
    GIANT_CHECK(r.ok && r.value["hand"] == "right");
    f.frames(0.6);
    const HandState::Hand* h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && h->stage == HandState::Stage::offered && h->palm_made && h->short_by < 0.2f);
    // Its palm lies beyond its wrist, away from it, level, and is solid there.
    GIANT_CHECK(h->palm_at.x > 62.5 && std::fabs(h->palm_at.z + 16.0) < 2.5 && h->palm_at.y > 0.2 && h->palm_at.y < 1.0);
    f.frames(0.1);
    GIANT_CHECK(std::fabs(f.under(h->palm_at.x, h->palm_at.z, 5.0) - h->palm_at.y) < 0.02);
    // The player put on it and lifted; then the giant slides along at 12 m/s under frames of two fixed steps
    // (a game at 30 frames a second): they ride its palm, never carried on past it.
    f.start_play({h->palm_at.x, h->palm_at.y + 1.8, h->palm_at.z});
    GIANT_CHECK(f.run("pick_up", {{"id", id}}).ok);
    f.frames(0.6);
    h = f.hands.find(id);
    GIANT_CHECK(h->carrying && h->stage == HandState::Stage::holding);
    double worst = 0.0;
    for (int i = 0; i < 45; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {50.0, 0.0, -20.0 - 0.4 * (i + 1)}}}).ok);
        const DVec3 was = f.hands.find(id)->palm_at;
        f.frame(1.0 / 30.0);
        // (The player is where the palm was sent the frame before: on it, a frame behind.)
        if (i > 1) worst = std::max(worst, apart(f.player(), was));
    }
    GIANT_CHECK(worst < 0.05);
    GIANT_CHECK(f.hands.find(id)->carrying);
}

GIANT_TEST("hands: a palm is not made solid over the player; another giant cannot take who one holds; a hand shrunk lets go") {
    Fixture f;
    const world::EntityId id = f.reacher();
    const world::EntityId other = f.reacher(0.0, 24.0);
    GIANT_CHECK(f.run("set_entity", {{"id", other}, {"rotation", {{"yaw", 180.0}}}}).ok); // (facing the first)
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty() && f.growth.grow(f.state.scene, other, 20.0f, 0.0).empty());
    f.frames(0.1);
    f.start_play({-4.0, 1.7, 12.0});
    const DVec3 stood = f.player();
    // A hand laid right where they stand: it lies there, not solid, and they are not pushed about.
    ai::CommandResult r = f.run("offer_hand", {{"id", id}, {"to", {stood.x, 0.0, stood.z - 1.5}}, {"seconds", 0.3}});
    GIANT_CHECK(r.ok);
    f.frames(0.6);
    r = f.run("get_hands");
    GIANT_CHECK(r.ok && r.value["hands"][0]["stage"] == "offered" && r.value["hands"][0].value("in_the_way", false));
    GIANT_CHECK(r.value["hands"][0]["palm"]["solid"] == false && f.hands.find(id)->palm == sim::k_no_body);
    GIANT_CHECK(apart(f.player(), stood) < 0.05);
    // Picked up from there: lifted onto it, its palm made under them, and held.
    r = f.run("pick_up", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["taking"] == true);
    f.frames(1.5);
    const HandState::Hand* h = f.hands.find(id);
    GIANT_CHECK(h->carrying && h->palm_made && h->stage == HandState::Stage::holding && f.play.carrier() == h->palm);
    // The other giant reaches for them (the ground under them) and may not take them.
    r = f.run("offer_hand", {{"id", other}, {"seconds", 0.3}});
    GIANT_CHECK(r.ok && std::fabs(r.value["to"][1].get<double>()) < 0.01);
    f.frames(0.6);
    GIANT_CHECK(text_of(f.run("pick_up", {{"id", other}})).find("carried by something else") != std::string::npos);
    GIANT_CHECK(f.hands.find(id)->carrying && f.play.carrier() == f.hands.find(id)->palm);
    // It shrinks to a person's size with them in its hand: let go when its palm is too small for them.
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 1.0f, 1.0).empty());
    f.frames(1.5);
    h = f.hands.find(id);
    GIANT_CHECK(h != nullptr && !h->carrying && f.play.carrier() == sim::k_no_body);
    GIANT_CHECK(h->why.find("too small") != std::string::npos);
    f.frames(3.0);
    GIANT_CHECK(std::fabs(f.player().y) < 0.5);
}
