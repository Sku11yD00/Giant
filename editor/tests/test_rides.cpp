// Riding and orders: the player set on a giant's shoulder from her hand or
// from where they stand on her, carried as she walks and grows, steering
// her, taken off again; and a giant told to come, stay, go, pick the player
// up, set them on her shoulder and put them down.
#include "../src/animation_state.h"
#include "../src/editor_commands.h"
#include "../src/follower_state.h"
#include "../src/growth_state.h"
#include "../src/hand_state.h"
#include "../src/limb_state.h"
#include "../src/mesh_library.h"
#include "../src/nav_state.h"
#include "../src/order_state.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/ride_state.h"
#include "../src/walker_state.h"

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

// `bytes` written to the ride tests' folder as `name`: its path.
std::string written(const char* name, const std::vector<u8>& bytes) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_ride_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / name;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path.generic_string();
}

std::string figure_file() { return written("reacher.glb", geometry::testing::skinned_reacher()); }

// A Character Creator rig's proportions and names: arms short for her height.
std::string creator_file() { return written("creator.glb", geometry::testing::skinned_creator_reacher()); }

// The same, her chest's bone capsule rising over the round of her shoulders.
std::string chested_file() { return written("creator chested.glb", geometry::testing::skinned_creator_chested()); }

constexpr double k_frame = 1.0 / 60.0;

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    AnimationState animation{nullptr};
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    PlayState play{physics};
    GrowthState growth;
    FollowerState followers;
    HandState hands;
    LimbState limbs;
    RideState rides;
    OrderState orders;
    EditorState state;
    std::string file = figure_file();
    Fixture() {
        state.meshes = &meshes;
        state.animation = &animation;
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.play = &play;
        state.growth = &growth;
        state.followers = &followers;
        state.hands = &hands;
        state.limbs = &limbs;
        state.rides = &rides;
        state.orders = &orders;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_animation_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        register_follower_commands(commands, state);
        register_hand_commands(commands, state);
        register_limb_commands(commands, state);
        register_ride_commands(commands, state);
        connect_walkers(state);
        connect_followers(state);
        connect_orders(state);
        walkers.size_of = [this](world::EntityId id) { return growth.size(id); };
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {600, 1, 600}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
    // A figure with no body of its own (as a walker's entity), playing its idle clip (`clip`) or none.
    world::EntityId figure(double x = 0.0, double z = 0.0, bool clip = true) {
        const ai::CommandResult r =
            run("create_entity", {{"shape", "mesh"}, {"mesh", file}, {"position", {x, 0.0, z}}, {"body", "none"}});
        GIANT_CHECK(r.ok);
        const world::EntityId id = r.ok ? r.value["id"].get<world::EntityId>() : 0;
        if (clip) GIANT_CHECK(run("set_animation", {{"id", id}, {"clip", "idle"}}).ok);
        return id;
    }
    HandState::Around around() { return {state.scene, physics, animation, meshes, &growth, &walkers, &play}; }
    RideState::Around rides_around() { return {around(), hands, &walkers}; }
    // A frame as main runs one.
    void frame(double seconds = k_frame) {
        nav.follow(state.scene, state.scene.untaken_changes());
        nav.update(state.scene);
        const world::SceneChanges changes = state.scene.take_changes();
        const bool playing = play.before_step(state.scene, state.camera, state.scene_generation, seconds);
        orders.update({rides_around(), rides}, seconds);
        {
            FollowerState::Leader leader;
            const auto p = play.playing() ? play.player() : std::nullopt;
            if (p) leader = {p->position, play.settings().body.radius};
            followers.update(state.scene, physics, walkers, p ? &leader : nullptr, seconds);
        }
        walkers.before_step(state.scene, seconds);
        physics.update(state.scene, changes, seconds);
        walkers.after_step();
        if (playing) play.after_step(state.camera, seconds);
        growth.place(state.scene, {&physics.poses(), &walkers.poses()}, nullptr);
        hands.update(around(), seconds);
        animation.update(state.scene, meshes, changes, seconds);
        hands.follow(around(), seconds);
        rides.update(rides_around(), seconds);
        const auto played = play.player();
        limbs.update({state.scene, physics, animation, meshes, &growth, &walkers, &hands,
                      played ? played->position : state.camera.position});
        growth.update(state.scene, physics.simulating(), physics.runs(), seconds);
    }
    void frames(double seconds) {
        for (int i = 0; i < static_cast<int>(seconds / k_frame + 0.5); ++i) frame();
    }
    // Frames until `done` (true), `seconds` at most (false).
    template <typename Done> bool until(double seconds, Done done) {
        for (int i = 0; i < static_cast<int>(seconds / k_frame + 0.5); ++i) {
            if (done()) return true;
            frame();
        }
        return done();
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
    DVec3 feet(world::EntityId id) { return walkers.feet_of(state.scene, id).value_or(DVec3{}); }
    std::string order_state(world::EntityId id) {
        const OrderState::Order* o = orders.find(id);
        return o != nullptr ? OrderState::to_string(o->state) : "none";
    }
};

double apart(const DVec3& a, const DVec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

std::string text_of(const ai::CommandResult& r) { return r.ok ? std::string() : r.error; }

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

} // namespace

GIANT_TEST("rides: from her hand the player is set on her shoulder, carried as she moves and grows, and taken off into her hand") {
    Fixture f;
    const world::EntityId id = f.figure(0.0, 0.0, false); // (with no clip of its own: it stands as its file has it)
    f.frame();
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", id}})), "not simulating"));
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.5);
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", id}})), "nobody plays"));
    const float reach = f.hands.reach_of(f.around(), id).value_or(HandState::Reach{}).far;
    GIANT_CHECK(reach > 5.0f);
    f.start_play({0.0, 2.0, 0.6 * static_cast<double>(reach)});
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", 999}})), "no entity") && has(text_of(f.run("ride", {{"id", id}})), "not on"));
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", id}, {"shoulder", "middle"}})), "left"));
    GIANT_CHECK(has(text_of(f.run("dismount")), "nobody rides") && f.run("get_ride").value["riding"] == false);
    // Picked up, then set on her shoulder: her hand comes by it first.
    GIANT_CHECK(f.run("pick_up", {{"id", id}}).ok);
    GIANT_CHECK(f.until(30.0, [&] {
        const HandState::Hand* h = f.hands.find(id);
        return h != nullptr && h->carrying && h->stage == HandState::Stage::holding;
    }));
    const double held_at = f.player().position.y;
    ai::CommandResult r = f.run("ride", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["riding"] == true && r.value["stage"] == "handing" && r.value["shoulder"] == "left");
    // Lifted across no faster than 8 m/s.
    double fastest = 0.0;
    bool lifted = false;
    for (int i = 0; i < 1800 && f.rides.riding() != nullptr && f.rides.riding()->stage != RideState::Stage::riding; ++i) {
        const bool mounting = f.rides.riding()->stage == RideState::Stage::mounting;
        const DVec3 was = f.player().position;
        f.frame();
        if (mounting && f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::mounting) {
            fastest = std::max(fastest, apart(f.player().position, was) / k_frame);
            lifted = true;
        }
    }
    GIANT_CHECK(lifted && fastest > 0.5 && fastest < 1.1 * static_cast<double>(RideState::k_lift_speed));
    GIANT_CHECK(f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding);
    const RideState::Ride* ride = f.rides.riding();
    GIANT_CHECK(ride != nullptr);
    if (ride == nullptr) return;
    GIANT_CHECK(f.player().carrier == ride->seat && f.player().position.y > held_at + 1.0);
    GIANT_CHECK(apart(f.player().position, ride->seat_at) < 0.3);
    GIANT_CHECK(f.physics.entity_of(ride->seat) == id);
    // Her hand goes back.
    GIANT_CHECK(f.until(15.0, [&] { return f.hands.find(id) == nullptr; }));
    r = f.run("get_ride");
    GIANT_CHECK(r.ok && r.value["stage"] == "riding" && r.value["id"] == id && r.value["seat"]["solid"] == true);
    // Told again: nothing changes; another giant: refused.
    GIANT_CHECK(f.run("ride", {{"id", id}}).ok && has(text_of(f.run("ride", {{"id", id}, {"shoulder", "right"}})), "other shoulder"));
    // Moved under them: carried.
    for (int i = 1; i <= 120; ++i) {
        GIANT_CHECK(f.run("set_entity", {{"id", id}, {"position", {0.05 * i, 0.0, 0.0}}}).ok);
        f.frame();
    }
    f.frames(0.5);
    GIANT_CHECK(f.rides.riding() != nullptr && f.player().carrier == f.rides.riding()->seat);
    GIANT_CHECK(apart(f.player().position, f.rides.riding()->seat_at) < 0.5 && f.player().position.x > 4.0);
    // Grown under them: the seat is made again, they stay on it.
    const double before = f.player().position.y;
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 30.0f, 2.0).empty());
    f.frames(3.0);
    GIANT_CHECK(f.rides.riding() != nullptr && f.player().carrier == f.rides.riding()->seat);
    GIANT_CHECK(f.player().position.y > 1.3 * before && apart(f.player().position, f.rides.riding()->seat_at) < 0.6);
    // Off into her hand, then down.
    r = f.run("dismount");
    GIANT_CHECK(r.ok && r.value["stage"] == "leaving");
    GIANT_CHECK(f.until(40.0, [&] { return f.rides.riding() == nullptr; }));
    const HandState::Hand* hand = f.hands.find(id);
    GIANT_CHECK(hand != nullptr && hand->carrying && f.player().carrier == hand->palm);
    GIANT_CHECK(f.until(20.0, [&] { return f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::holding; }));
    GIANT_CHECK(f.run("put_down", {{"id", id}, {"withdraw", true}}).ok);
    GIANT_CHECK(f.until(30.0, [&] { return f.play.carrier() == sim::k_no_body; }));
    f.frames(1.0);
    GIANT_CHECK(f.player().position.y < 3.0);
}

GIANT_TEST("rides: from where they stand on her; steered by who rides; let go on her shoulder; too small, hidden") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId small = f.figure(200.0, 0.0);
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(1.0);
    f.start_play({0.0, 2.0, 30.0});
    // Stood on her shoulder (her limbs are bodies): lifted onto the seat from there.
    const AnimationState::Animated* a = f.animation.find(id);
    GIANT_CHECK(a != nullptr && f.limbs.bodies_of(id) > 0);
    if (a == nullptr) return;
    const anim::ReachJoints joints = anim::find_reach_joints(a->skinned->skeleton);
    const Mat4& m = a->model[joints.upper_arm[0]];
    const DVec3 shoulder{static_cast<double>(m.at(0, 3)) * 20.0, static_cast<double>(m.at(1, 3)) * 20.0, static_cast<double>(m.at(2, 3)) * 20.0};
    GIANT_CHECK(f.play.put_at({shoulder.x, shoulder.y + 3.0, shoulder.z}));
    f.frames(0.1);
    GIANT_CHECK(f.until(5.0, [&] { return f.player().on_ground; }));
    GIANT_CHECK(f.physics.entity_of(f.player().ground) == id);
    ai::CommandResult r = f.run("ride", {{"id", id}, {"shoulder", "left"}});
    GIANT_CHECK(r.ok && r.value["stage"] == "mounting" && r.value["shoulder"] == "left");
    GIANT_CHECK(f.until(10.0, [&] { return f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding; }));
    GIANT_CHECK(f.rides.riding() != nullptr && f.player().carrier == f.rides.riding()->seat);
    // Their keys walk her: forward is where they look (yaw 90 looks down -x).
    f.play.look(90.0f, 0.0f);
    PlayerInput keys;
    keys.forward = 1.0f;
    f.play.set_input(keys);
    f.frames(4.0);
    GIANT_CHECK(f.rides.riding() != nullptr && f.rides.riding()->steered);
    GIANT_CHECK(f.feet(id).x < -4.0 && std::fabs(f.feet(id).z) < 2.0);
    GIANT_CHECK(f.player().carrier == f.rides.riding()->seat && apart(f.player().position, f.rides.riding()->seat_at) < 2.5);
    // Let go of: she stops. Not steered when told not to be.
    f.play.set_input({});
    f.frames(0.5);
    const DVec3 stopped = f.feet(id);
    f.frames(1.0);
    GIANT_CHECK(!f.rides.riding()->steered && apart(f.feet(id), stopped) < 0.2);
    GIANT_CHECK(f.run("ride", {{"id", id}, {"steer", false}}).ok);
    f.play.set_input(keys);
    f.frames(1.0);
    GIANT_CHECK(apart(f.feet(id), stopped) < 0.2);
    f.play.set_input({});
    // Let go where they stand: free, on her shoulder still.
    const double up = f.player().position.y;
    r = f.run("dismount", {{"to", "shoulder"}});
    GIANT_CHECK(r.ok && r.value["riding"] == false && f.play.carrier() == sim::k_no_body);
    f.frames(1.0);
    GIANT_CHECK(f.player().position.y > up - 2.0 && f.physics.entity_of(f.player().ground) == id);
    // Hidden while ridden: let go.
    GIANT_CHECK(f.run("ride", {{"id", id}}).ok);
    GIANT_CHECK(f.until(10.0, [&] { return f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding; }));
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", false}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.rides.riding() == nullptr && f.play.carrier() == sim::k_no_body);
    // Shrunk under them: too narrow to ride now, they are let go.
    GIANT_CHECK(f.run("set_entity", {{"id", id}, {"visible", true}}).ok);
    f.frames(0.5);
    // (Hidden, her walker let her go: she stands where the scene has her again.)
    GIANT_CHECK(f.play.put_at({shoulder.x, shoulder.y + 3.0, shoulder.z}));
    f.frames(0.1);
    GIANT_CHECK(f.until(5.0, [&] { return f.player().on_ground; }));
    r = f.run("ride", {{"id", id}});
    GIANT_CHECK(r.ok);
    GIANT_CHECK(f.until(10.0, [&] { return f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding; }));
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 2.0f, 0.0).empty());
    f.frames(0.5);
    GIANT_CHECK(f.rides.riding() == nullptr && f.play.carrier() == sim::k_no_body);
    // A shoulder too narrow seats nobody (stood on its offered palm).
    GIANT_CHECK(f.growth.grow(f.state.scene, small, 2.5f, 0.0).empty());
    GIANT_CHECK(f.play.put_at({200.0, 0.0, 6.0}));
    f.frames(0.5);
    GIANT_CHECK(f.run("offer_hand", {{"id", small}, {"to", {200.0, 0.0, 1.0}}}).ok);
    GIANT_CHECK(f.until(20.0, [&] { return f.hands.find(small) != nullptr && f.hands.find(small)->palm_made &&
                                           f.hands.find(small)->stage == HandState::Stage::offered; }));
    const DVec3 palm = f.hands.find(small) != nullptr ? f.hands.find(small)->palm_at : DVec3{};
    GIANT_CHECK(f.play.put_at({palm.x, palm.y + 0.05, palm.z}));
    f.frames(0.1);
    GIANT_CHECK(f.until(3.0, [&] { return f.player().on_ground; }));
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", small}})), "too narrow"));
    // Stopping the simulation lets go.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("get_ride").value["riding"] == false);
}

GIANT_TEST("orders: come, ride, go, put down and pick up are worked through; one that follows waits; bad ones refused") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.frame();
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "stay"}})), "not simulating"));
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.5);
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "come"}})), "nobody plays"));
    f.start_play({0.0, 2.0, 80.0});
    GIANT_CHECK(has(text_of(f.run("order", {{"id", 999}, {"order", "stay"}})), "no entity"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "go"}})), "`to`"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "dance"}})), "must be one of"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "put_down"}})), "holds nobody"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "none"}})), "no order"));
    // Come: she walks to within her reach, faces the player and stays: no nearer than her hand
    // (laid a hand's length and a little short of them) and no further than it reaches.
    ai::CommandResult r = f.run("order", {{"id", id}, {"order", "come"}});
    GIANT_CHECK(r.ok && r.value["order"] == "come" && r.value["state"] == "walking");
    GIANT_CHECK(f.until(60.0, [&] { return f.order_state(id) == "staying"; }));
    const HandState::Reach reach = f.hands.reach_of(f.around(), id).value_or(HandState::Reach{});
    const double gap = std::hypot(f.feet(id).x - f.player().position.x, f.feet(id).z - f.player().position.z);
    GIANT_CHECK(gap < static_cast<double>(reach.far) &&
                gap >= static_cast<double>(reach.near + reach.hand + HandState::short_of_player(f.around())));
    r = f.run("get_orders");
    GIANT_CHECK(r.ok && r.value["orders"].size() == 1 && r.value["orders"][0]["state"] == "staying" && r.value["max"] == 16);
    // Ride: picked up and set on her shoulder.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "ride"}, {"steer", false}}).ok);
    GIANT_CHECK(f.until(90.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done");
    if (f.orders.find(id) != nullptr && !f.orders.find(id)->why.empty()) GIANT_CHECK(f.orders.find(id)->why == "");
    GIANT_CHECK(f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding && !f.rides.riding()->steer);
    // Go: she walks there with them aboard, and stays.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "go"}, {"to", {60.0, 0.0, 0.0}}}).ok);
    GIANT_CHECK(f.orders.walking(id));
    GIANT_CHECK(f.until(90.0, [&] { return f.order_state(id) != "walking"; }));
    GIANT_CHECK(f.order_state(id) == "staying" && std::hypot(f.feet(id).x - 60.0, f.feet(id).z) < 10.0);
    GIANT_CHECK(f.rides.riding() != nullptr && f.player().carrier == f.rides.riding()->seat && f.player().position.x > 40.0);
    // Put down: off her shoulder into her hand, laid on the ground, free.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "put_down"}}).ok);
    GIANT_CHECK(f.until(120.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done");
    f.frames(1.0);
    GIANT_CHECK(f.rides.riding() == nullptr && f.play.carrier() == sim::k_no_body && f.player().position.y < 3.0);
    // Pick up: taken from where they now stand, held.
    GIANT_CHECK(f.until(30.0, [&] { return f.hands.find(id) == nullptr; }));
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "pick_up"}}).ok);
    GIANT_CHECK(f.until(120.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done" && f.hands.find(id) != nullptr && f.hands.find(id)->carrying);
    GIANT_CHECK(has(text_of(f.run("order", {{"id", id}, {"order", "put_down"}, {"to", {1e9, 0.0, 0.0}}})), "to[0]"));
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "put_down"}}).ok);
    GIANT_CHECK(f.until(120.0, [&] { return f.order_state(id) == "done"; }));
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "none"}}).ok && f.orders.orders().empty());
    // Stopping the simulation forgets all.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "stay"}}).ok && f.orders.orders().size() == 1);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("get_orders").value["orders"].empty());
}

GIANT_TEST("orders: one told to stay does not follow; told to follow she does; a player who walks off is come to again") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.5);
    f.start_play({0.0, 2.0, 150.0});
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "stay"}}).ok);
    GIANT_CHECK(f.run("follow", {{"id", id}}).ok);
    f.frames(3.0);
    GIANT_CHECK(apart(f.feet(id), {0.0, 0.0, 0.0}) < 0.5 && f.orders.busy(id));
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "follow"}}).ok && !f.orders.busy(id));
    f.frames(5.0);
    GIANT_CHECK(f.feet(id).z > 10.0);
    // Pick up, the player moved away while she reaches: she comes again and takes them.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "pick_up"}}).ok);
    GIANT_CHECK(f.until(60.0, [&] { return f.order_state(id) == "reaching"; }));
    const DVec3 was = f.player().position;
    GIANT_CHECK(f.play.put_at({was.x + 40.0, 0.0, was.z + 40.0}));
    GIANT_CHECK(f.until(180.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done" && f.orders.find(id)->tries >= 1);
    const HandState::Hand* hand = f.hands.find(id);
    GIANT_CHECK(hand != nullptr && hand->carrying);
}

GIANT_TEST("rides: the nearer shoulder; one at once; an order walks her before the rider's keys; her hand goes back when a mount is given up") {
    Fixture f;
    const world::EntityId id = f.figure();
    const world::EntityId other = f.figure(150.0, 0.0);
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty() && f.growth.grow(f.state.scene, other, 20.0f, 0.0).empty());
    f.frames(1.0);
    f.start_play({0.0, 2.0, 30.0});
    const AnimationState::Animated* a = f.animation.find(id);
    GIANT_CHECK(a != nullptr);
    if (a == nullptr) return;
    const anim::ReachJoints joints = anim::find_reach_joints(a->skinned->skeleton);
    // Stood on her right shoulder, no side asked for: that one.
    const Mat4& m = a->model[joints.upper_arm[1]];
    GIANT_CHECK(f.play.put_at({static_cast<double>(m.at(0, 3)) * 20.0, static_cast<double>(m.at(1, 3)) * 20.0 + 3.0,
                               static_cast<double>(m.at(2, 3)) * 20.0}));
    f.frames(0.1);
    GIANT_CHECK(f.until(5.0, [&] { return f.player().on_ground; }));
    ai::CommandResult r = f.run("ride", {{"id", id}});
    GIANT_CHECK(r.ok && r.value["shoulder"] == "right");
    GIANT_CHECK(f.until(10.0, [&] { return f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::riding; }));
    // Another giant, while they ride this one: refused, by command and by order.
    GIANT_CHECK(has(text_of(f.run("ride", {{"id", other}})), "rides entity"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", other}, {"order", "pick_up"}})), "rides entity"));
    GIANT_CHECK(has(text_of(f.run("order", {{"id", other}, {"order", "ride"}})), "rides entity"));
    GIANT_CHECK(f.orders.orders().empty());
    // Their keys held toward -x, she is told to go to +x: the order has her, and is not stopped for the keys.
    f.play.look(90.0f, 0.0f);
    PlayerInput keys;
    keys.forward = 1.0f;
    keys.sprint = true;
    f.play.set_input(keys);
    f.frames(1.0);
    GIANT_CHECK(f.rides.riding()->steered && f.feet(id).x < -1.0);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "go"}, {"to", {60.0, 0.0, 0.0}}}).ok);
    f.frames(0.5);
    GIANT_CHECK(f.order_state(id) == "walking" && !f.rides.riding()->steered);
    GIANT_CHECK(f.until(90.0, [&] { return f.order_state(id) != "walking"; }));
    GIANT_CHECK(f.order_state(id) == "staying" && f.feet(id).x > 45.0);
    // Arrived, the order only has her stay: the keys walk her again.
    f.frames(2.0);
    GIANT_CHECK(f.rides.riding() != nullptr && f.rides.riding()->steered && f.feet(id).x < 45.0);
    f.play.set_input({});
    f.frames(0.5);
    // Off into her hand: it holds them before her chest, not by her shoulder.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "none"}}).ok);
    GIANT_CHECK(f.run("dismount").ok);
    GIANT_CHECK(f.until(60.0, [&] { return f.rides.riding() == nullptr; }));
    GIANT_CHECK(f.until(30.0, [&] { return f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::holding; }));
    const HandState::Hand* hand = f.hands.find(id);
    GIANT_CHECK(hand != nullptr && hand->carrying && !hand->high);
    // Set on her shoulder again, and gone elsewhere while her hand brings them: the ride is given up, her hand taken back.
    GIANT_CHECK(f.run("ride", {{"id", id}}).ok && f.rides.riding() != nullptr && f.rides.riding()->stage == RideState::Stage::handing);
    f.frames(0.5);
    GIANT_CHECK(f.play.put_at({-100.0, 0.0, -100.0}));
    f.frames(0.5);
    GIANT_CHECK(f.rides.riding() == nullptr && f.play.carrier() == sim::k_no_body);
    GIANT_CHECK(f.until(30.0, [&] { return f.hands.find(id) == nullptr; }));
}

GIANT_TEST("orders: gone, stopped or dropped mid-way; what was being done for one is stopped; her entity removed") {
    Fixture f;
    const world::EntityId id = f.figure();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.5);
    f.start_play({0.0, 2.0, 120.0});
    // Dropped while she walks to them: she stops where she is.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "come"}}).ok);
    f.frames(2.0);
    GIANT_CHECK(f.feet(id).z > 3.0);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "none"}}).ok);
    const DVec3 stopped = f.feet(id);
    f.frames(2.0);
    GIANT_CHECK(apart(f.feet(id), stopped) < 0.5);
    // A new order that cannot begin leaves the one she had.
    // (One with a body of its own cannot be walked: `go` fails as it begins.)
    const ai::CommandResult made = f.run("create_entity", {{"shape", "cube"}, {"position", {-80.0, 1.0, -80.0}}});
    const world::EntityId block = made.ok ? made.value["id"].get<world::EntityId>() : 0;
    GIANT_CHECK(f.run("order", {{"id", block}, {"order", "stay"}}).ok);
    GIANT_CHECK(!f.run("order", {{"id", block}, {"order", "go"}, {"to", {0.0, 0.0, 0.0}}}).ok);
    GIANT_CHECK(f.orders.find(block) != nullptr && f.orders.find(block)->kind == OrderState::Kind::stay);
    GIANT_CHECK(f.run("order", {{"id", block}, {"order", "none"}}).ok);
    // A new order stops what the old one was doing: told to stay as she comes, she stops.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "come"}}).ok);
    f.frames(1.0);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "stay"}}).ok);
    const DVec3 stayed = f.feet(id);
    f.frames(2.0);
    GIANT_CHECK(apart(f.feet(id), stayed) < 0.5);
    // Her hand down for them when the order is dropped: taken back.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "pick_up"}}).ok);
    GIANT_CHECK(f.until(120.0, [&] { return f.order_state(id) == "reaching"; }));
    GIANT_CHECK(f.hands.find(id) != nullptr);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "none"}}).ok);
    GIANT_CHECK(f.until(30.0, [&] { return f.hands.find(id) == nullptr; }));
    GIANT_CHECK(f.play.carrier() == sim::k_no_body);
    // Play stopped while she comes: the order fails, and she stops.
    GIANT_CHECK(f.play.put_at({0.0, 0.0, 300.0}));
    f.frames(0.2);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "pick_up"}}).ok);
    f.frames(1.0);
    GIANT_CHECK(f.order_state(id) == "walking");
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.order_state(id) == "failed" && has(f.orders.find(id)->why, "nobody plays"));
    const DVec3 halted = f.feet(id);
    f.frames(1.0);
    GIANT_CHECK(apart(f.feet(id), halted) < 0.5);
    // Ridden, then her entity removed: the ride and her order go, the player is let go.
    f.start_play({f.feet(id).x, 2.0, f.feet(id).z + 8.0});
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "ride"}}).ok);
    GIANT_CHECK(f.until(240.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done" && f.rides.riding() != nullptr);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "stay"}}).ok);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {id}}}).ok);
    f.frames(0.2);
    GIANT_CHECK(f.rides.riding() == nullptr && f.play.carrier() == sim::k_no_body && f.orders.orders().empty());
}

GIANT_TEST("orders: a giant whose hand is laid from her feet out, grown beside the player, backs off a hand's length") {
    // Her hand reaches the ground at her toes (`near` 0): she still stands no nearer than her
    // hand, which is laid short of them, and once there stays, a little nearer or not.
    Fixture f;
    const world::EntityId id = f.figure();
    f.frame();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 20.0f, 0.0).empty());
    f.frames(0.5);
    f.start_play({0.0, 2.0, 1.5});
    const std::optional<HandState::Reach> reach = f.hands.reach_of(f.around(), id);
    GIANT_CHECK(reach.has_value() && reach->near == 0.0f && reach->hand > 0.0f);
    const double least = reach ? static_cast<double>(reach->hand + HandState::short_of_player(f.around())) : 0.0;
    GIANT_CHECK(std::hypot(f.feet(id).x - f.player().position.x, f.feet(id).z - f.player().position.z) < least);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "come"}}).ok);
    GIANT_CHECK(f.until(60.0, [&] { return f.order_state(id) == "staying" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "staying");
    GIANT_CHECK(std::hypot(f.feet(id).x - f.player().position.x, f.feet(id).z - f.player().position.z) >= least);
}

GIANT_TEST("orders: a Character Creator giant grown beside the player comes off to where her hand reaches, and lays it by them") {
    Fixture f;
    const ai::CommandResult made = f.run("create_entity", {{"shape", "mesh"}, {"mesh", creator_file()}, {"position", {0.0, 0.0, 0.0}},
                                                           {"body", "none"}});
    GIANT_CHECK(made.ok);
    const world::EntityId id = made.ok ? made.value["id"].get<world::EntityId>() : 0;
    f.frame();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 12.0f, 0.0).empty());
    f.frames(0.5);
    // The player just before her toes: nearer than her hand can be laid by them.
    f.start_play({0.0, 2.0, 2.0});
    const std::optional<HandState::Reach> reach = f.hands.reach_of(f.around(), id);
    GIANT_CHECK(reach.has_value() && reach->near > 0.0f && reach->far > 3.0f * reach->near);
    const double least = reach ? static_cast<double>(reach->near + reach->hand + HandState::short_of_player(f.around())) : 0.0;
    GIANT_CHECK(std::hypot(f.feet(id).x - f.player().position.x, f.feet(id).z - f.player().position.z) < least);
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "come"}}).ok);
    GIANT_CHECK(f.until(60.0, [&] { return f.order_state(id) == "staying" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "staying");
    const double gap = std::hypot(f.feet(id).x - f.player().position.x, f.feet(id).z - f.player().position.z);
    GIANT_CHECK(gap >= least);
    // Where she stays, her hand lies by them.
    const ai::CommandResult offered = f.run("offer_hand", {{"id", id}});
    GIANT_CHECK(offered.ok);
    if (!offered.ok) GIANT_CHECK(offered.error == "");
    GIANT_CHECK(f.until(30.0, [&] { return f.hands.find(id) != nullptr && f.hands.find(id)->stage == HandState::Stage::offered; }));
}

GIANT_TEST("rides: a Character Creator giant's seat stands over her chest's capsule, which rises over her shoulder") {
    // Her limbs are bodies at this size. The seat was set clear of her upper arm's and collar's
    // capsules only: it stood within her chest's, which pushed the player up and aside as they
    // were lifted onto it (with a chest's ball bigger, as the owner's character's is, off it).
    Fixture f;
    f.file = chested_file();
    const world::EntityId id = f.figure(0.0, 0.0, false);
    f.frame();
    f.simulate();
    GIANT_CHECK(f.growth.grow(f.state.scene, id, 12.0f, 0.0).empty());
    f.frames(0.5);
    f.start_play({0.0, 2.0, 8.0});
    GIANT_CHECK(f.limbs.stats().bodies > 0);
    // She comes, takes them in her hand, and sets them on her shoulder.
    GIANT_CHECK(f.run("order", {{"id", id}, {"order", "pick_up"}}).ok);
    GIANT_CHECK(f.until(60.0, [&] { return f.order_state(id) == "done" || f.order_state(id) == "failed"; }));
    GIANT_CHECK(f.order_state(id) == "done");
    const ai::CommandResult asked = f.run("ride", {{"id", id}});
    GIANT_CHECK(asked.ok);
    if (!asked.ok) std::fprintf(stderr, "    %s\n", asked.error.c_str());
    GIANT_CHECK(f.until(30.0, [&] { return f.rides.riding() == nullptr || f.rides.riding()->stage == RideState::Stage::riding; }));
    // Nothing of hers stands up through the seat: from just over it, down, the seat is met first.
    const RideState::Ride* seated = f.rides.riding();
    GIANT_CHECK(seated != nullptr);
    if (seated == nullptr) return;
    sim::PhysicsWorld::RayFilter hers;
    hers.accept = [&](sim::BodyId body, u64) { return f.physics.stand_in(body) == id; };
    const auto met = f.physics.world().raycast(seated->seat_at + DVec3{0.0, 0.5, 0.0}, {0.0f, -1.0f, 0.0f}, 2.0, hers);
    GIANT_CHECK(met.has_value() && met->body == seated->seat);
    f.frames(3.0);
    const RideState::Ride* ride = f.rides.riding();
    GIANT_CHECK(ride != nullptr && ride->stage == RideState::Stage::riding);
    if (ride == nullptr) return;
    GIANT_CHECK(f.player().carrier == ride->seat && f.player().ground == ride->seat &&
                apart(f.player().position, ride->seat_at) < 0.3);
}
