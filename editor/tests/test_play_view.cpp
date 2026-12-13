// The player's view: first person, third person (the camera behind the
// eyes, kept out of the ground and walls, gliding between), and the figure
// drawn as the player's body.
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/nav_state.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/walker_state.h"

#include "giant_test.h"

#include <cmath>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

constexpr double k_frame = 1.0 / 60.0;

struct Fixture {
    ai::CommandRegistry commands;
    PhysicsState physics;
    NavState nav{nullptr, nullptr, nullptr};
    WalkerState walkers{physics, nav};
    PlayState play{physics};
    EditorState state;
    Fixture() {
        state.physics = &physics;
        state.nav = &nav;
        state.walkers = &walkers;
        state.play = &play;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_nav_commands(commands, state);
        register_walker_commands(commands, state);
        connect_walkers(state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId make(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // A frame as main has them.
    void frame(double seconds = k_frame) {
        const bool playing = play.before_step(state.scene, state.camera, state.scene_generation, seconds);
        walkers.before_step(state.scene, seconds);
        physics.update(state.scene, state.scene.take_changes(), seconds);
        walkers.after_step();
        if (playing) play.after_step(state.camera, seconds);
        play.place_figure(state.scene, walkers);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) frame();
    }
    void begin(double x = 0.0, double z = 0.0) {
        state.camera.position = {x, 3.0, z};
        state.camera.yaw_degrees = 0.0f;
        state.camera.pitch_degrees = 0.0f;
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        frames(90); // (on the ground, the eyes settled)
    }
    double back() const { return length(state.camera.position - play.eyes()); }
};

} // namespace

GIANT_TEST("play view: third person stands the camera behind and over the eyes, glides there and back, and first is as it was") {
    Fixture f;
    f.begin();
    const DVec3 eye = f.play.eyes();
    GIANT_CHECK(f.play.view_now() == PlayState::View::first && f.play.view_back() == 0.0f && f.state.camera.position == eye);
    GIANT_CHECK(std::fabs(eye.y - 1.65) < 0.05);
    const auto off = [&] { return f.state.camera.position - f.play.eyes(); };
    // Third: it glides back (not there in a frame), then stands 4 m behind eyes that look down -z, half a metre up.
    ai::CommandResult r = f.run("set_player_view", {{"view", "third"}});
    GIANT_CHECK(r.ok && r.value["view"] == "third" && r.value["view_distance"] == 4.0);
    f.frame();
    GIANT_CHECK(f.play.view_back() > 0.2f && f.play.view_back() < 2.0f && f.play.eyes() == eye);
    f.frames(120);
    GIANT_CHECK(f.play.view_back() == 4.0f);
    GIANT_CHECK(std::fabs(off().z - 4.0) < 1e-3 && std::fabs(off().x) < 1e-3 && std::fabs(off().y - 0.5) < 1e-3);
    // Where it looks is the player's still, and the report has both places.
    GIANT_CHECK(f.state.camera.yaw_degrees == 0.0f && f.state.camera.pitch_degrees == 0.0f);
    r = f.run("get_player");
    GIANT_CHECK(r.value["view"] == "third" && std::fabs(r.value["view_back"].get<double>() - 4.0) < 1e-4 &&
                std::fabs(r.value["camera"][2].get<double>() - r.value["eye"][2].get<double>() - 4.0) < 1e-3);
    // Looking down, it rises behind; turned, it swings round: yaw 90 looks down -x, so it stands down +x.
    f.play.look(0.0f, -30.0f);
    f.frames(2);
    GIANT_CHECK(std::fabs(off().y - 2.5) < 1e-3 && std::fabs(off().z - 4.0 * std::cos(0.5235988)) < 1e-3);
    f.play.look(90.0f, 0.0f);
    f.frames(2);
    GIANT_CHECK(std::fabs(off().x - 4.0) < 1e-3 && std::fabs(off().z) < 1e-3 && std::fabs(off().y - 0.5) < 1e-3);
    // Looking up, it comes down behind the player but never under the knees (half a metre over the feet): not into the ground.
    f.play.look(90.0f, 60.0f);
    f.frames(2);
    GIANT_CHECK(std::fabs(f.state.camera.position.y - 0.5) < 0.06 && std::fabs(off().x - 2.0) < 1e-2 && f.play.view_back() == 4.0f);
    f.play.look(90.0f, 0.0f);
    // Further and nearer, within what it may be; zoomed by a share.
    GIANT_CHECK(f.run("set_player_view", {{"distance", 12}}).ok);
    f.frames(120);
    GIANT_CHECK(std::fabs(off().x - 12.0) < 1e-3);
    GIANT_CHECK(f.run("set_player_view", {{"zoom", 1.5}}).value["view_distance"] == 18.0);
    GIANT_CHECK(f.run("set_player_view", {{"zoom", 0.5}}).value["view_distance"] == 9.0);
    GIANT_CHECK(!f.run("set_player_view", {{"distance", 0.5}}).ok && !f.run("set_player_view", {{"distance", 301}}).ok);
    GIANT_CHECK(!f.run("set_player_view", {{"zoom", 0}}).ok && !f.run("set_player_view", {{"view", "second"}}).ok);
    f.play.set_view_distance(1e9f);
    GIANT_CHECK(f.play.view_distance() == PlayState::k_max_view_distance);
    f.play.set_view_distance(std::nanf(""));
    GIANT_CHECK(f.play.view_distance() == PlayState::k_max_view_distance);
    GIANT_CHECK(f.run("set_player_view", {{"distance", 1}, {"zoom", 0.1}}).value["view_distance"] == 1.0);
    // The mouse wheel: a notch away nearer, towards further back, within what it may be; in first person nothing.
    {
        platform::InputEvent wheel;
        wheel.type = platform::InputEvent::Type::mouse_wheel;
        GIANT_CHECK(f.run("set_player_view", {{"distance", 12}}).ok);
        wheel.y = 1.0f;
        f.play.handle_input({wheel}, false);
        GIANT_CHECK(std::fabs(f.play.view_distance() - 12.0f / PlayState::k_wheel_step) < 1e-3f);
        wheel.y = -2.0f;
        f.play.handle_input({wheel}, false);
        GIANT_CHECK(std::fabs(f.play.view_distance() - 12.0f * PlayState::k_wheel_step) < 1e-3f);
        wheel.y = -1000.0f;
        for (int i = 0; i < 10; ++i) f.play.handle_input({wheel}, false);
        GIANT_CHECK(f.play.view_distance() == PlayState::k_max_view_distance);
        wheel.y = 1000.0f;
        for (int i = 0; i < 10; ++i) f.play.handle_input({wheel}, false);
        GIANT_CHECK(f.play.view_distance() == PlayState::k_min_view_distance);
        f.play.set_view(PlayState::View::first);
        wheel.y = -3.0f;
        f.play.handle_input({wheel}, false);
        GIANT_CHECK(f.play.view_distance() == PlayState::k_min_view_distance);
        f.play.set_view(PlayState::View::third);
    }
    // A long boom over flat ground looking a little up: still over the ground, all the way out.
    GIANT_CHECK(f.run("set_player_view", {{"distance", 150}}).ok);
    f.play.look(90.0f, 5.0f);
    f.frames(240);
    GIANT_CHECK(f.state.camera.position.y > 0.45 && off().x > 140.0);
    f.play.look(90.0f, 0.0f);
    GIANT_CHECK(f.run("set_player_view", {{"distance", 4}}).ok);
    f.frames(240);
    // A frame of no time, or of none that can be counted: it stays where it is.
    const DVec3 stood = f.state.camera.position;
    f.play.after_step(f.state.camera, 0.0);
    GIANT_CHECK(length(f.state.camera.position - stood) < 1e-6);
    f.play.after_step(f.state.camera, std::nan(""));
    GIANT_CHECK(length(f.state.camera.position - stood) < 1e-6);
    // Toggled: first again, gliding in until it is at the eyes (coming down to them as it comes, no drop
    // at the end); toggled again: third.
    r = f.run("set_player_view", {{"view", "toggle"}});
    GIANT_CHECK(r.ok && r.value["view"] == "first");
    f.frame();
    GIANT_CHECK(f.play.view_back() > 0.0f);
    {
        double was = off().y, most_drop = 0.0;
        for (int i = 0; i < 120; ++i) {
            f.frame();
            most_drop = std::max(most_drop, was - off().y);
            was = off().y;
        }
        GIANT_CHECK(most_drop < 0.1);
    }
    GIANT_CHECK(f.play.view_back() == 0.0f && f.state.camera.position == f.play.eyes());
    GIANT_CHECK(f.run("set_player_view", {{"view", "toggle"}}).value["view"] == "third");
    f.frames(120);
    GIANT_CHECK(std::fabs(off().x - 4.0) < 1e-3);
    // A player start set from the view is the player's eyes, not the camera behind them.
    r = f.run("set_player_start");
    GIANT_CHECK(r.ok && std::fabs(r.value["position"][0].get<double>() - f.play.eyes().x) < 1e-6);
    // Play stopped and begun again: the view is the game's still, and the camera begins at the eyes.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok && f.play.view_back() == 0.0f);
    r = f.run("get_player");
    GIANT_CHECK(r.value["view"] == "third" && !r.value.contains("view_back"));
    f.begin();
    GIANT_CHECK(f.play.view_now() == PlayState::View::third && std::fabs(off().z - 4.0) < 1e-3);
    // A key may toggle it.
    GIANT_CHECK(key_may_run("set_player_view"));
}

GIANT_TEST("play view: the camera is kept out of walls behind the player at once, and out of what carries the player") {
    Fixture f;
    // A wall 2 m behind where the player will stand (its near face at z = 1.75).
    const world::EntityId wall = f.make({{"shape", "cube"}, {"position", {0, 2, 2}}, {"scale", {8, 4, 0.5}}});
    f.begin();
    GIANT_CHECK(f.run("set_player_view", {{"view", "third"}}).ok);
    double most = 0.0;
    for (int i = 0; i < 120; ++i) {
        f.frame();
        most = std::max(most, f.state.camera.position.z);
    }
    // Never in or past the wall: k_view_clear before it.
    GIANT_CHECK(most < 1.75 - 0.29 && f.state.camera.position.z > 0.9);
    GIANT_CHECK(f.play.view_back() < 1.6f && f.play.view_back() > 1.3f);
    // Turned so nothing is behind: out to its distance (gliding).
    f.play.look(90.0f, 0.0f);
    f.frame();
    GIANT_CHECK(f.back() < 3.0);
    f.frames(120);
    GIANT_CHECK(std::fabs(f.state.camera.position.x - f.play.eyes().x - 4.0) < 1e-3);
    // Turned back to the wall: clear of it in that same frame, not glided in through it.
    f.play.look(0.0f, 0.0f);
    f.frame();
    GIANT_CHECK(f.state.camera.position.z < 1.75 - 0.29);
    // The wall gone: nothing in the way behind.
    GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({wall})}}).ok);
    f.frames(120);
    GIANT_CHECK(std::fabs(f.state.camera.position.z - f.play.eyes().z - 4.0) < 1e-3);
    // Something that moves (a crate, 1 m behind): the camera does not mind it...
    const world::EntityId crate = f.make({{"shape", "cube"}, {"position", {0, 1.5, 2.5}}, {"scale", {3, 3, 3}}, {"body", "dynamic"}});
    f.frames(120);
    GIANT_CHECK(std::fabs(f.state.camera.position.z - f.play.eyes().z - 4.0) < 1e-2);
    // ...until it carries the player: then the camera is not inside it.
    GIANT_CHECK(f.run("carry_player", {{"entity", crate}}).ok);
    f.frames(30);
    const auto face_of = [&](world::EntityId id, double placed) {
        const auto it = f.physics.poses().find(id);
        return (it != f.physics.poses().end() ? it->second.position.z : placed) - 1.5;
    };
    GIANT_CHECK(f.state.camera.position.z < face_of(crate, 2.5) - 0.25 && f.play.view_back() < 3.0f);
    GIANT_CHECK(f.run("carry_player", {{"release", true}}).ok);
    f.frames(60);
    GIANT_CHECK(std::fabs(f.state.camera.position.z - f.play.eyes().z - 4.0) < 1e-2);
    // Carried on a body that is part of something (a giant's palm, said to be hers): the camera
    // is kept out of her other bodies too. Here a crate before the player carries it, and is
    // said to be part of the crate behind.
    const world::EntityId before = f.make({{"shape", "cube"}, {"position", {0, 1.5, -3.5}}, {"scale", {3, 3, 3}}, {"body", "dynamic"}});
    f.frames(60);
    GIANT_CHECK(f.run("carry_player", {{"entity", before}}).ok);
    f.frames(30);
    GIANT_CHECK(f.state.camera.position.z > face_of(crate, 2.5)); // (carried by the one before it: the one behind is not in the way)
    GIANT_CHECK(f.play.carry_on(f.play.carrier(), crate));
    f.frames(30);
    GIANT_CHECK(f.state.camera.position.z < face_of(crate, 2.5) - 0.25);
    GIANT_CHECK(f.run("carry_player", {{"release", true}}).ok);
}

GIANT_TEST("play view: the player's figure stands where the player does in third person, and is out of sight in first") {
    Fixture f;
    const world::EntityId body = f.make({{"shape", "cube"}, {"position", {30, 0.9, 30}}, {"scale", {0.5, 1.8, 0.3}}, {"body", "none"}});
    const world::EntityId solid = f.make({{"shape", "cube"}, {"position", {40, 0.5, 40}}});
    // What cannot be one: no such entity, one with a body, one that walks.
    GIANT_CHECK(!f.run("set_player_view", {{"figure", 9999}}).ok && !f.run("set_player_view", {{"figure", solid}}).ok);
    GIANT_CHECK(f.play.figure() == 0 && !f.play.figure_pose());
    ai::CommandResult r = f.run("set_player_view", {{"figure", body}});
    GIANT_CHECK(r.ok && r.value["figure"] == body && r.value["playing"] == false);
    // Not playing: drawn where the scene has it.
    f.frame();
    GIANT_CHECK(!f.play.figure_pose() && !f.walkers.poses().contains(body) && !f.walkers.holds(body));
    f.begin();
    const auto pose = [&] { return f.walkers.poses().at(body); };
    // First person: held out of sight, far under the feet.
    GIANT_CHECK(f.play.figure_pose() && !f.play.figure_pose()->shown && f.walkers.holds(body));
    GIANT_CHECK(pose().position.y < -9000.0 && std::fabs(pose().position.x) < 0.01);
    // (Left there: walking on does not move it, so nothing is drawn again for it.)
    {
        const DVec3 left = pose().position;
        PlayerInput on;
        on.forward = 1.0f;
        f.play.set_input(on);
        f.frames(30);
        f.play.set_input({});
        f.frames(30);
        (void)f.walkers.take_moved();
        f.frames(5);
        GIANT_CHECK(pose().position == left && f.walkers.take_moved().empty());
    }
    // Third: where the player stands (a cube's middle half its height over the feet), its +z where the player looks.
    GIANT_CHECK(f.run("set_player_view", {{"view", "third"}}).ok);
    f.frames(120);
    const auto p = f.play.player();
    GIANT_CHECK(p && f.play.figure_pose()->shown);
    GIANT_CHECK(length(pose().position - (p->position + DVec3{0.0, 0.9, 0.0})) < 0.02);
    Vec3 front = rotate(pose().rotation, Vec3{0.0f, 0.0f, 1.0f});
    GIANT_CHECK(std::fabs(front.x) < 1e-3f && front.z < -0.999f && pose().scale == Vec3(0.5f, 1.8f, 0.3f));
    // The scene's own place for it is not touched.
    GIANT_CHECK(f.state.scene.find(body)->transform.position == DVec3(30.0, 0.9, 30.0));
    // It turns with the player (yaw 90 looks down -x) and goes where the player walks.
    f.play.look(90.0f, 0.0f);
    PlayerInput walk;
    walk.forward = 1.0f;
    f.play.set_input(walk);
    f.frames(60);
    front = rotate(pose().rotation, Vec3{0.0f, 0.0f, 1.0f});
    const auto walked = f.play.player();
    GIANT_CHECK(front.x < -0.999f && walked && walked->position.x < -3.0);
    GIANT_CHECK(length(pose().position - (walked->position + DVec3{0.0, 0.9, 0.0})) < 0.1);
    // How it walks, for its clips: the player's speed over the ground; none standing.
    GIANT_CHECK(f.play.figure_pose()->velocity.x < -3.0f && f.play.figure_pose()->velocity.y == 0.0f);
    f.play.set_input({});
    f.frames(30);
    GIANT_CHECK(length(f.play.figure_pose()->velocity) < 0.05f);
    // Seen from k_figure_from back, and until the camera is nearer than k_figure_until: not on and off at the edge.
    {
        GIANT_CHECK(f.run("set_player_view", {{"view", "first"}}).ok);
        float last_shown = 100.0f, first_shown = 0.0f;
        for (int i = 0; i < 120; ++i) {
            f.frame();
            if (f.play.figure_pose()->shown) last_shown = f.play.view_back();
        }
        GIANT_CHECK(!f.play.figure_pose()->shown && last_shown < PlayState::k_figure_from && last_shown >= PlayState::k_figure_until);
        GIANT_CHECK(f.run("set_player_view", {{"view", "third"}}).ok);
        for (int i = 0; i < 120 && first_shown == 0.0f; ++i) {
            f.frame();
            if (f.play.figure_pose()->shown) first_shown = f.play.view_back();
        }
        GIANT_CHECK(first_shown >= PlayState::k_figure_from);
        // (Named again as it is: shown as it was.)
        GIANT_CHECK(f.run("set_player_view", {{"figure", body}}).ok && f.play.figure_pose()->shown);
        f.frames(120);
    }
    // Stepped on by a command: the figure with it.
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.1}}).ok && f.play.figure_pose()->shown);
    // First again: out of sight once the camera is in near its head.
    GIANT_CHECK(f.run("set_player_view", {{"view", "first"}}).ok);
    f.frames(120);
    GIANT_CHECK(pose().position.y < -9000.0);
    // No figure: let go (drawn where the scene has it). Another: that one held, the first let go.
    GIANT_CHECK(f.run("set_player_view", {{"figure", 0}}).ok);
    f.frame();
    GIANT_CHECK(!f.walkers.poses().contains(body) && !f.walkers.holds(body));
    const world::EntityId other = f.make({{"shape", "cube"}, {"position", {35, 0.9, 30}}, {"scale", {0.5, 1.8, 0.3}}, {"body", "none"}});
    GIANT_CHECK(f.run("set_player_view", {{"figure", body}, {"view", "third"}}).ok);
    f.frames(60);
    GIANT_CHECK(f.walkers.holds(body) && f.run("set_player_view", {{"figure", other}}).ok);
    f.frame();
    GIANT_CHECK(!f.walkers.holds(body) && !f.walkers.poses().contains(body) && f.walkers.holds(other) && f.walkers.poses().contains(other));
    // The figure removed from the scene: left, nothing held.
    GIANT_CHECK(f.run("delete_entities", {{"ids", Json::array({other})}}).ok);
    f.frames(2);
    GIANT_CHECK(!f.walkers.holds(other) && !f.walkers.poses().contains(other));
    // One given a body since: not held (it would be drawn on the player while its body stood elsewhere).
    GIANT_CHECK(f.run("set_player_view", {{"figure", body}}).ok);
    f.frames(2);
    GIANT_CHECK(f.walkers.holds(body) && f.run("set_entity", {{"id", body}, {"body", "fixed"}}).ok);
    f.frames(2);
    GIANT_CHECK(!f.walkers.holds(body) && !f.walkers.poses().contains(body));
    GIANT_CHECK(f.run("set_entity", {{"id", body}, {"body", "none"}}).ok);
    // Another scene: no figure, whatever has its number there.
    {
        Fixture g;
        g.play.set_figure(1, g.state.scene.identity() + 1);
        g.begin();
        GIANT_CHECK(g.play.figure() == 0 && !g.walkers.holds(1));
    }
    // Play stopped: let go.
    GIANT_CHECK(f.run("set_player_view", {{"figure", body}}).ok);
    f.frames(2);
    GIANT_CHECK(f.walkers.holds(body));
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(!f.walkers.holds(body) && !f.walkers.poses().contains(body));
}

GIANT_TEST("walkers: an entity held is drawn where it is told, gives way when it is sent walking, and is let go with the walkers") {
    Fixture f;
    const world::EntityId a = f.make({{"shape", "cube"}, {"position", {5, 0.9, 5}}, {"scale", {0.5, 1.8, 0.5}}, {"body", "none"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    f.frame();
    (void)f.walkers.take_redraw();
    (void)f.walkers.take_moved();
    GIANT_CHECK(!f.walkers.hold(f.state.scene, 9999, {}, 0.0f) && !f.walkers.let_go(a));
    // Held: its first pose has its cell built again, a move after moves it in place, the same pose again is nothing.
    GIANT_CHECK(f.walkers.hold(f.state.scene, a, {1.0, 0.0, 2.0}, 0.0f) && f.walkers.holds(a));
    GIANT_CHECK(length(f.walkers.poses().at(a).position - DVec3(1.0, 0.9, 2.0)) < 1e-6);
    GIANT_CHECK(f.walkers.take_redraw() == std::vector<world::EntityId>{a} && f.walkers.take_moved().empty());
    GIANT_CHECK(f.walkers.hold(f.state.scene, a, {1.0, 0.0, 2.0}, 0.0f) && f.walkers.take_moved().empty());
    GIANT_CHECK(f.walkers.hold(f.state.scene, a, {1.5, 0.0, 2.0}, 1.0f));
    GIANT_CHECK(f.walkers.take_moved() == std::vector<world::EntityId>{a} && f.walkers.take_redraw().empty());
    // The frames between leave it be.
    f.frames(3);
    GIANT_CHECK(length(f.walkers.poses().at(a).position - DVec3(1.5, 0.9, 2.0)) < 1e-6);
    // Let go: drawn where the scene has it again.
    GIANT_CHECK(f.walkers.let_go(a) && !f.walkers.holds(a) && !f.walkers.poses().contains(a));
    GIANT_CHECK(f.walkers.take_redraw() == std::vector<world::EntityId>{a});
    // Sent walking: the walker has it, and it is not held again while it walks.
    GIANT_CHECK(f.walkers.hold(f.state.scene, a, {1.0, 0.0, 2.0}, 0.0f));
    GIANT_CHECK(f.walkers.walk_to(f.state.scene, a, {8.0, 0.0, 8.0}, 1.4f).empty());
    GIANT_CHECK(!f.walkers.holds(a) && f.walkers.find(a) != nullptr && !f.walkers.hold(f.state.scene, a, {1.0, 0.0, 2.0}, 0.0f));
    GIANT_CHECK(!f.run("set_player_view", {{"figure", a}}).ok);
    GIANT_CHECK(f.walkers.stop(a));
    // The simulation stopped: let go with the walkers.
    GIANT_CHECK(f.walkers.hold(f.state.scene, a, {1.0, 0.0, 2.0}, 0.0f));
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    f.frame();
    GIANT_CHECK(!f.walkers.holds(a) && !f.walkers.poses().contains(a));
}
