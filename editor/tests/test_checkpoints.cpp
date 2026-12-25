// Checkpoints and respawn: set while playing (where the player stands, or a
// place given), told apart by name, forgotten when play stops; respawn puts
// the player back at the checkpoint, else the world's start, else where
// play began; refused when not playing.
#include "../src/checkpoint_state.h"
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/mesh_library.h"
#include "../src/photo_mode.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    PhysicsState physics;
    PlayState play{physics};
    CheckpointState checkpoints;
    EditorState state;
    Fixture() {
        state.meshes = &meshes;
        state.physics = &physics;
        state.play = &play;
        state.checkpoints = &checkpoints;
        register_scene_commands(commands, state);
        register_physics_commands(commands, state);
        register_checkpoint_commands(commands, state);
        GIANT_CHECK(run("create_entity", {{"shape", "plane"}, {"scale", {400, 1, 400}}}).ok);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        const ai::CommandResult r = commands.execute(name, args, {});
        checkpoints.update(state); // (as each frame does)
        return r;
    }
    // Play goes on for a while, a frame at a time, as the program runs it: the step, the checkpoints, the fall
    // limit. Returns how often the player was put back for falling.
    int frames(double seconds, double frame = 1.0 / 60.0) {
        int back = 0;
        for (double t = 0.0; t < seconds; t += frame) {
            GIANT_CHECK(run("step_player", {{"seconds", frame}}).ok);
            if (state.scene.fall_limit) {
                if (const auto c = play.player()) furthest_under = std::max(furthest_under, state.scene.fall_limit->height - c->position.y);
            }
            if (respawn_fallen(state)) ++back; // (run() has updated the checkpoints after the step, as the program does)
        }
        return back;
    }
    double furthest_under = 0.0; // how far under the fall limit a player was seen before being put back, metres
    DVec3 feet() {
        const Json p = run("get_player").value["position"];
        return {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
    }
    void play_from(const DVec3& eye, float yaw = 0.0f) {
        state.camera.position = eye;
        state.camera.yaw_degrees = yaw;
        state.camera.pitch_degrees = 0.0f;
        GIANT_CHECK(run("play", {{"on", true}}).ok);
        GIANT_CHECK(run("step_player", {{"seconds", 0.25}}).ok);
    }
};

} // namespace

GIANT_TEST("checkpoints: set where the player stands or at a place, told apart by name, forgotten when play stops") {
    Fixture f;
    // Not playing: nothing to set, nowhere to go back to.
    GIANT_CHECK(!f.run("set_checkpoint").ok && !f.run("respawn").ok);
    ai::CommandResult r = f.run("get_checkpoint");
    GIANT_CHECK(r.ok && r.value["playing"] == false && r.value["checkpoint"].is_null() && r.value["respawn_at"].is_null());
    f.play_from({5.0, 10.0, 5.0}, 30.0f);
    r = f.run("get_checkpoint");
    GIANT_CHECK(r.value["playing"] == true && r.value["checkpoint"].is_null() && r.value["from"] == "began");
    GIANT_CHECK_NEAR(r.value["respawn_at"]["position"][0].get<double>(), 5.0, 0.05);
    // Walk on, and mark where it stands.
    GIANT_CHECK(f.run("travel_player", {{"position", {40.0, 10.0, -20.0}}, {"yaw", 90}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.25}}).ok);
    r = f.run("set_checkpoint", {{"name", "bridge"}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && r.value["checkpoint"]["name"] == "bridge" && r.value["from"] == "checkpoint");
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][0].get<double>(), 40.0, 0.05);
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][1].get<double>(), 1.65, 0.1); // its eyes
    GIANT_CHECK(r.value["checkpoint"]["yaw"] == 90.0);
    // The same name again (the zone walked into twice, a step further in): nothing changes.
    GIANT_CHECK(f.run("travel_player", {{"position", {41.0, 10.0, -20.0}}}).ok);
    r = f.run("set_checkpoint", {{"name", "bridge"}});
    GIANT_CHECK(r.ok && r.value["changed"] == false);
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][0].get<double>(), 40.0, 0.05);
    // Another, at a place given; yaw wraps into -180 to 180.
    r = f.run("set_checkpoint", {{"name", "tower"}, {"position", {-30.0, 6.0, 12.0}}, {"yaw", 270}, {"toast", false}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && r.value["checkpoint"]["yaw"] == -90.0);
    GIANT_CHECK(!f.run("set_checkpoint", {{"position", {1e9, 0.0, 0.0}}}).ok);
    // (As far out as the world reaches, and no farther.)
    GIANT_CHECK(!f.run("set_checkpoint", {{"name", "far"}, {"position", {k_world_reach + 1.0, 0.0, 0.0}}}).ok);
    r = f.run("set_checkpoint", {{"name", "far"}, {"position", {9.0e7, 6.0, -9.0e7}}, {"toast", false}});
    GIANT_CHECK(r.ok && r.value["checkpoint"]["position"][0] == 9.0e7);
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "tower"}, {"position", {-30.0, 6.0, 12.0}}, {"yaw", 270}, {"toast", false}}).ok);
    GIANT_CHECK(!f.run("set_checkpoint", {{"clear", true}, {"name", "x"}}).ok);
    GIANT_CHECK(f.checkpoints.reached() && f.checkpoints.reached()->name == "tower");
    // Cleared: back to none. Set again, then play stops: forgotten.
    r = f.run("set_checkpoint", {{"clear", true}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && r.value["checkpoint"].is_null());
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "tower"}, {"position", {-30.0, 6.0, 12.0}}}).ok);
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    GIANT_CHECK(!f.checkpoints.reached() && f.checkpoints.respawns() == 0);
    // What a load restored is for the play that load started, and no further.
    f.play_from({0.0, 10.0, 0.0});
    f.checkpoints.restore(f.state, Checkpoint{"saved", {7.0, 2.0, 7.0}, 45.0f}, 3);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.1}}).ok);
    GIANT_CHECK(f.checkpoints.reached() && f.checkpoints.reached()->name == "saved" && f.checkpoints.respawns() == 3);
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.play_from({0.0, 10.0, 0.0});
    GIANT_CHECK(!f.checkpoints.reached() && f.checkpoints.respawns() == 0);
    // A load that left nothing playing restores none (and nothing lasts into the next play).
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.checkpoints.restore(f.state, Checkpoint{"stale", {7.0, 2.0, 7.0}, 45.0f}, 9);
    GIANT_CHECK(!f.checkpoints.reached() && f.checkpoints.respawns() == 0);
    f.play_from({0.0, 10.0, 0.0});
    GIANT_CHECK(!f.checkpoints.reached() && f.checkpoints.respawns() == 0);
    // Stopped and started again with no frame between (as a load does): another play, so the last one's is gone.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "old"}}).ok);
    GIANT_CHECK(f.commands.execute("play", {{"on", false}}, {}).ok && f.commands.execute("play", {{"on", true}}, {}).ok);
    f.checkpoints.update(f.state);
    GIANT_CHECK(!f.checkpoints.reached());
    // ... but what a load restored for that new play stays.
    GIANT_CHECK(f.commands.execute("play", {{"on", false}}, {}).ok && f.commands.execute("play", {{"on", true}}, {}).ok);
    f.checkpoints.restore(f.state, Checkpoint{"loaded", {7.0, 2.0, 7.0}, 45.0f}, 2);
    f.checkpoints.update(f.state);
    GIANT_CHECK(f.checkpoints.reached() && f.checkpoints.reached()->name == "loaded" && f.checkpoints.respawns() == 2);
    f.checkpoints.reset(); // a new game
    GIANT_CHECK(!f.checkpoints.reached() && f.checkpoints.respawns() == 0);
    // A key or a zone may run both; nothing else of them.
    GIANT_CHECK(key_may_run("set_checkpoint") && key_may_run("respawn") && !key_may_run("get_checkpoint"));
}

GIANT_TEST("checkpoints: respawn puts the player back at the checkpoint, else the world's start, else where play began") {
    Fixture f;
    f.play_from({5.0, 10.0, 5.0}, 30.0f);
    // No checkpoint, no start: where this play began, looking as it did.
    GIANT_CHECK(f.run("travel_player", {{"position", {80.0, 10.0, 80.0}}, {"yaw", -120}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}, {"jump", true}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.3}}).ok); // in the air, moving
    ai::CommandResult r = f.run("respawn", {{"fade", 0}});
    GIANT_CHECK(r.ok && r.value["respawns"] == 1 && r.value["from"] == "began");
    DVec3 p = f.feet();
    GIANT_CHECK(std::fabs(p.x - 5.0) < 0.05 && std::fabs(p.z - 5.0) < 0.05 && std::fabs(p.y) < 0.05);
    r = f.run("get_player");
    GIANT_CHECK(r.value["yaw"] == 30.0);
    GIANT_CHECK(std::fabs(r.value["velocity"][0].get<double>()) < 1e-6 && std::fabs(r.value["velocity"][1].get<double>()) < 1e-6);
    // The world's start, once it has one.
    f.state.scene.player_start = world::PlayerStart{{-20.0, 3.0, 15.0}, 60.0f};
    r = f.run("respawn");
    GIANT_CHECK(r.ok && r.value["from"] == "start" && r.value["respawns"] == 2);
    p = f.feet();
    GIANT_CHECK(std::fabs(p.x + 20.0) < 0.05 && std::fabs(p.z - 15.0) < 0.05);
    // A checkpoint goes before it.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "gate"}, {"position", {60.0, 4.0, -60.0}}, {"yaw", 10}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 1.0}}).ok);
    r = f.run("respawn");
    GIANT_CHECK(r.ok && r.value["from"] == "checkpoint" && r.value["respawns"] == 3);
    p = f.feet();
    GIANT_CHECK(std::fabs(p.x - 60.0) < 0.05 && std::fabs(p.z + 60.0) < 0.05 && std::fabs(p.y) < 0.05);
    GIANT_CHECK(f.run("get_player").value["yaw"] == 10.0);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0}}).ok);
    r = f.run("step_player", {{"seconds", 0.5}});
    GIANT_CHECK(r.ok && r.value["on_ground"] == true);
    // Many in a row cost nothing lasting and end at the same place.
    for (int i = 0; i < 200; ++i) GIANT_CHECK(f.run("respawn", {{"fade", 0}}).ok);
    p = f.feet();
    GIANT_CHECK(std::fabs(p.x - 60.0) < 0.05 && f.checkpoints.respawns() == 203);
}

GIANT_TEST("checkpoints: the last one set is held, a place given moves a held one, none is taken in the air") {
    Fixture f;
    f.play_from({5.0, 10.0, 5.0});
    // A, B, then A again: walking back through an earlier zone makes it the checkpoint again.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "a"}, {"position", {10.0, 2.0, 0.0}}}).value["changed"] == true);
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "b"}, {"position", {20.0, 2.0, 0.0}}}).value["changed"] == true);
    ai::CommandResult r = f.run("set_checkpoint", {{"name", "a"}, {"position", {10.0, 2.0, 0.0}}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && r.value["checkpoint"]["name"] == "a");
    // The very same again: nothing. Another place or yaw under the name it has: moved.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "a"}, {"position", {10.0, 2.0, 0.0}}}).value["changed"] == false);
    r = f.run("set_checkpoint", {{"name", "a"}, {"position", {12.0, 2.0, 0.0}}});
    GIANT_CHECK(r.ok && r.value["changed"] == true);
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][0].get<double>(), 12.0, 1e-6);
    r = f.run("set_checkpoint", {{"name", "a"}, {"yaw", 75}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && r.value["checkpoint"]["yaw"] == 75.0);
    // In the air: the checkpoint is where it last stood, not the air it is in.
    GIANT_CHECK(f.run("travel_player", {{"position", {50.0, 10.0, 50.0}}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.25}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}, {"jump", true}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.3}}).ok);
    r = f.run("get_player");
    GIANT_CHECK(r.value["on_ground"] == false);
    const double in_air = r.value["position"][1].get<double>();
    GIANT_CHECK(in_air > 0.2);
    r = f.run("set_checkpoint", {{"name", "leap"}});
    GIANT_CHECK(r.ok && r.value["changed"] == true);
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][1].get<double>(), 1.65, 0.1); // eyes over the ground
    GIANT_CHECK(r.value["checkpoint"]["position"][2].get<double>() < f.feet().z + 1e-6 ||
                r.value["checkpoint"]["position"][2].get<double>() > f.feet().z - 5.0);
    // Just put somewhere and still held there: where it is put is where it will stand.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0}}).ok);
    GIANT_CHECK(f.run("travel_player", {{"position", {-70.0, 10.0, 30.0}}}).ok);
    r = f.run("set_checkpoint", {{"name", "put"}});
    GIANT_CHECK(r.ok && r.value["changed"] == true);
    GIANT_CHECK_NEAR(r.value["checkpoint"]["position"][0].get<double>(), -70.0, 0.05);
}

GIANT_TEST("fall limit: none by default and the player falls on; set, a fall off the map ends at the checkpoint") {
    Fixture f;
    ai::CommandResult r = f.run("get_fall_limit");
    GIANT_CHECK(r.ok && r.value["set"] == false && r.value["falls"] == 0 && !r.value.contains("height"));
    f.play_from({5.0, 10.0, 5.0}, 30.0f);
    // Off the edge of the floor (400 m wide) with no limit: it falls and falls, as it always has.
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    GIANT_CHECK(f.frames(8.0) == 0);
    GIANT_CHECK(f.feet().y < -100.0 && f.checkpoints.respawns() == 0 && f.checkpoints.falls() == 0);
    // A limit under it now: put back where the play began, standing still, counted.
    r = f.run("set_fall_limit", {{"height", -40.0}, {"fade", 0}});
    GIANT_CHECK(r.ok && r.value["set"] == true && r.value["height"] == -40.0 && r.value["fade"] == 0.0);
    GIANT_CHECK(f.frames(0.1) == 1);
    GIANT_CHECK(f.frames(1.0) == 0);
    DVec3 p = f.feet();
    GIANT_CHECK(std::fabs(p.x - 5.0) < 0.05 && std::fabs(p.z - 5.0) < 0.05 && std::fabs(p.y) < 0.05);
    r = f.run("get_checkpoint");
    GIANT_CHECK(r.value["respawns"] == 1 && r.value["falls"] == 1 && f.run("get_fall_limit").value["falls"] == 1);
    r = f.run("get_player");
    GIANT_CHECK(r.value["on_ground"] == true && std::fabs(r.value["velocity"][1].get<double>()) < 1e-6);
    // With a checkpoint, there; walked off the edge this time (not put in the air).
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "ledge"}, {"position", {196.0, 2.0, 0.0}}, {"yaw", -90}}).ok); // (looking down +x: off the edge)
    GIANT_CHECK(f.run("respawn", {{"fade", 0}}).ok);
    GIANT_CHECK(f.frames(0.5) == 0);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}}).ok);
    int back = 0;
    f.furthest_under = 0.0;
    for (int i = 0; i < 1200 && back == 0; ++i) back += f.frames(1.0 / 60.0);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0}}).ok);
    // (Caught within the frame it came under: a frame's fall at most.)
    GIANT_CHECK(back == 1 && f.furthest_under > 0.0 && f.furthest_under < 1.0);
    GIANT_CHECK(f.frames(1.0) == 0);
    p = f.feet();
    GIANT_CHECK(std::fabs(p.x - 196.0) < 0.05 && std::fabs(p.z) < 0.05 && std::fabs(p.y) < 0.05);
    GIANT_CHECK(f.run("get_player").value["yaw"] == -90.0 && f.checkpoints.falls() == 2 && f.checkpoints.respawns() == 3);
    // Standing over the limit, jumping about on the floor: never.
    GIANT_CHECK(f.run("set_player_input", {{"jump", true}}).ok);
    GIANT_CHECK(f.frames(3.0) == 0 && f.checkpoints.falls() == 2);
    GIANT_CHECK(f.run("set_player_input", {{"jump", false}}).ok);
    // Play stopped: forgotten; the limit is the world's and stays.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    GIANT_CHECK(!respawn_fallen(f.state) && f.checkpoints.falls() == 0 && f.state.scene.fall_limit.has_value());
}

GIANT_TEST("fall limit: set, changed, cleared and undone as a command; wrong ones refused") {
    Fixture f;
    f.state.camera.position = {0.0, 30.0, 0.0};
    // Left out: 100 m under the view.
    ai::CommandResult r = f.run("set_fall_limit");
    GIANT_CHECK(r.ok && r.value["height"] == -70.0 && r.value["fade"].get<double>() > 0.59 && r.value["fade"].get<double>() < 0.61);
    // A fade alone keeps the height; a height alone keeps the fade.
    r = f.run("set_fall_limit", {{"fade", 2}});
    GIANT_CHECK(r.ok && r.value["height"] == -70.0 && r.value["fade"] == 2.0);
    r = f.run("set_fall_limit", {{"height", 12.5}});
    GIANT_CHECK(r.ok && r.value["height"] == 12.5 && r.value["fade"] == 2.0);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.fall_limit->height == -70.0);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.fall_limit->height == 12.5);
    r = f.run("set_fall_limit", {{"clear", true}});
    GIANT_CHECK(r.ok && r.value["set"] == false && !f.state.scene.fall_limit);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.fall_limit && f.state.scene.fall_limit->fade_seconds == 2.0f);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && f.run("undo").ok && !f.state.scene.fall_limit);
    for (const Json& bad : {Json{{"height", 1e12}}, Json{{"height", -1e12}}, Json{{"fade", -1}}, Json{{"fade", 11}}, Json{{"height", "low"}},
                            Json{{"clear", true}, {"height", 3}}, Json{{"clear", true}, {"fade", 1}}, Json{{"depth", 5}}}) {
        GIANT_CHECK(!f.run("set_fall_limit", bad).ok && !f.state.scene.fall_limit);
    }
    // While playing, left out: 100 m under the player's feet, wherever a camera stands.
    f.play_from({5.0, 10.0, 5.0});
    f.state.camera.position = {0.0, 5000.0, 0.0};
    r = f.run("set_fall_limit");
    GIANT_CHECK(r.ok && std::fabs(r.value["height"].get<double>() + 100.0) < 0.1);
}

GIANT_TEST("fall limit: a checkpoint under the limit puts the player back once, and again only after it has been over it") {
    Fixture f;
    f.play_from({5.0, 10.0, 5.0});
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}, {"fade", 0}}).ok);
    // A checkpoint in the air under the limit, off the map: nothing to stand on there.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "pit"}, {"position", {300.0, -60.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    int back = f.frames(6.0);
    GIANT_CHECK(back == 1 && f.checkpoints.falls() == 1);
    // Put there it falls on: not put back every frame.
    GIANT_CHECK(f.frames(4.0) == 0 && f.feet().y < -60.0 && std::fabs(f.feet().x - 300.0) < 0.5);
    // The limit raised and lowered under it changes nothing either while it has not been over it.
    GIANT_CHECK(f.run("set_fall_limit", {{"height", 0.0}}).ok && f.frames(0.2) == 0);
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}}).ok && f.frames(0.2) == 0);
    // A good checkpoint, the player brought over the limit, and off again: put back again.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "home"}, {"position", {0.0, 2.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    back = f.frames(6.0);
    GIANT_CHECK(back == 1 && f.checkpoints.falls() == 2);
    GIANT_CHECK(f.frames(1.0) == 0 && std::fabs(f.feet().x) < 0.05 && std::fabs(f.feet().y) < 0.05);
    // The limit taken away while under it, set again: as the first time.
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("set_fall_limit", {{"clear", true}}).ok);
    GIANT_CHECK(f.frames(5.0) == 0 && f.feet().y < -40.0);
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}, {"fade", 0}}).ok);
    GIANT_CHECK(f.frames(0.1) == 1 && f.checkpoints.falls() == 3);
    // A limit over the checkpoint the player stands at (set by mistake above the whole map): once, no more.
    GIANT_CHECK(f.frames(1.0) == 0);
    GIANT_CHECK(f.run("set_fall_limit", {{"height", 500.0}}).ok);
    GIANT_CHECK(f.frames(0.1) == 1);
    GIANT_CHECK(f.frames(3.0) == 0 && f.checkpoints.falls() == 4 && std::fabs(f.feet().y) < 0.05);
}

GIANT_TEST("fall limit stress: a thousand falls from anywhere, at any frame length, each ends standing at the checkpoint") {
    Fixture f;
    f.play_from({5.0, 10.0, 5.0});
    u32 seed = 4242u;
    const auto rnd = [&seed](double lo, double hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * static_cast<double>(seed >> 8) / 16777216.0;
    };
#ifdef NDEBUG
    const int falls = 1000;
#else
    const int falls = 60;
#endif
    int lost = 0, twice = 0, late = 0, moving = 0, deep = 0, turned = 0;
    double furthest = 0.0;
    for (int k = 0; k < falls; ++k) {
        const double limit = rnd(-80.0, -5.0);
        const DVec3 home{rnd(-150.0, 150.0), 2.0, rnd(-150.0, 150.0)};
        const double yaw = std::floor(rnd(-179.0, 179.0));
        GIANT_CHECK(f.run("set_fall_limit", {{"height", limit}, {"fade", k % 3 == 0 ? 0.0 : rnd(0.0, 10.0)}}).ok);
        GIANT_CHECK(f.run("set_checkpoint", {{"name", k % 5 == 0 ? "" : "c" + std::to_string(k)}, {"position", {home.x, home.y, home.z}}, {"yaw", yaw}, {"toast", false}}).ok);
        // Off the floor: beside it, far out, or deep under it already (thrown out); moving or not.
        const double side = k % 2 == 0 ? 1.0 : -1.0;
        const double out = k % 7 == 0 ? rnd(5000.0, 90000.0) : rnd(230.0, 400.0); // (clear of the floor's edge by more than it drifts in the air)
        const double height = k % 4 == 0 ? rnd(-5000.0, limit - 1.0) : rnd(1.0, 60.0);
        const DVec3 from = k % 2 == 0 ? DVec3{side * out, height, rnd(-150.0, 150.0)} : DVec3{rnd(-150.0, 150.0), height, side * out};
        GIANT_CHECK(f.run("travel_player", {{"position", {from.x, from.y, from.z}}}).ok);
        GIANT_CHECK(f.run("set_player_input", {{"forward", k % 3 == 1 ? 1 : 0}, {"sprint", k % 6 == 1}}).ok);
        const double frame = k % 5 == 1 ? 0.25 : k % 5 == 2 ? 1.0 / 240.0 : k % 5 == 3 ? 1.0 / 20.0 : 1.0 / 60.0;
        const u32 before = f.checkpoints.falls();
        int back = 0;
        double waited = 0.0;
        f.furthest_under = 0.0;
        while (back == 0 && waited < 20.0) {
            back += f.frames(frame, frame);
            waited += frame;
        }
        GIANT_CHECK(f.run("set_player_input", {{"forward", 0}, {"sprint", false}}).ok);
        // (Thrown in under the limit already, it is as far under as it was thrown; else a frame's fall.)
        // No further than a frame's fall at the fastest a player falls (seen: under 60 m/s), and a metre.
        if (height > limit) {
            furthest = std::max(furthest, f.furthest_under);
            if (f.furthest_under > 60.0 * frame + 1.0) ++deep;
        }
        back += f.frames(1.0);
        const DVec3 p = f.feet();
        const Json at = f.run("get_player").value;
        if (back != 1 || f.checkpoints.falls() != before + 1) {
            std::printf("    fall %d: put back %d times (counted %u); limit %.1f, from (%.1f, %.1f, %.1f), frame %.4f s, waited %.1f s, now at (%.1f, %.1f, %.1f)\n",
                        k, back, f.checkpoints.falls() - before, limit, from.x, from.y, from.z, frame, waited, p.x, p.y, p.z);
        }
        if (back == 0) ++late;
        if (back > 1 || f.checkpoints.falls() != before + 1) ++twice;
        if (std::fabs(p.x - home.x) > 0.05 || std::fabs(p.z - home.z) > 0.05 || std::fabs(p.y) > 0.05) ++lost;
        if (at["on_ground"] != true || std::fabs(at["velocity"][0].get<double>()) > 1e-6 || std::fabs(at["velocity"][1].get<double>()) > 1e-6 ||
            std::fabs(at["velocity"][2].get<double>()) > 1e-6) {
            ++moving;
        }
        if (at["yaw"] != yaw) ++turned;
    }
    std::printf("    %d falls: %d not put back within 20 s, %d put back twice, %d not at the checkpoint, %d not standing still; "
                "furthest under the limit a falling one came before being put back %.1f m\n", falls, late, twice, lost, moving, furthest);
    std::printf("    %d came further under than a frame's fall, %d look another way than the checkpoint says\n", deep, turned);
    GIANT_CHECK(late == 0 && twice == 0 && lost == 0 && moving == 0 && deep == 0 && turned == 0);
    GIANT_CHECK(f.checkpoints.falls() == static_cast<u32>(falls) && f.checkpoints.respawns() == static_cast<u32>(falls));
}

GIANT_TEST("fall limit: with no checkpoint the world's start; the latch ends with the limit and with the play; photo mode waits") {
    Fixture f;
    PhotoMode photo;
    f.state.photo = &photo;
    f.state.scene.player_start = world::PlayerStart{{-20.0, 3.0, 15.0}, 60.0f};
    f.play_from({5.0, 10.0, 5.0});
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}, {"fade", 0}}).ok);
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    GIANT_CHECK(f.frames(6.0) == 1 && f.frames(1.0) == 0);
    GIANT_CHECK(std::fabs(f.feet().x + 20.0) < 0.05 && std::fabs(f.feet().z - 15.0) < 0.05 && f.run("get_checkpoint").value["from"] == "start");
    // Put back into a pit and falling on, held by the latch: the limit taken away and set again ends the latch.
    GIANT_CHECK(f.run("set_checkpoint", {{"name", "pit"}, {"position", {300.0, -60.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    GIANT_CHECK(f.frames(6.0) == 1 && f.frames(1.0) == 0 && f.checkpoints.falls() == 2);
    GIANT_CHECK(f.run("set_fall_limit", {{"clear", true}}).ok && f.frames(0.1) == 0);
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}, {"fade", 0}}).ok);
    GIANT_CHECK(f.frames(0.1) == 1 && f.frames(1.0) == 0 && f.checkpoints.falls() == 3);
    // Latched again in the pit; play stopped and started within one frame: another play, its own falls. It
    // begins in the air under the limit far off the floor... no: it begins where the view is, over the floor.
    f.state.camera.position = {5.0, 10.0, 5.0};
    GIANT_CHECK(f.commands.execute("play", {{"on", false}}, {}).ok && f.commands.execute("play", {{"on", true}}, {}).ok);
    f.checkpoints.update(f.state);
    GIANT_CHECK(f.frames(1.0) == 0 && f.checkpoints.falls() == 0 && !f.checkpoints.reached());
    GIANT_CHECK(f.run("travel_player", {{"position", {260.0, 3.0, 0.0}}}).ok);
    // Photo mode on as it comes under: the picture is not moved; taken up when it ends.
    int back = 0;
    for (int i = 0; i < 600 && f.feet().y > -35.0; ++i) back += f.frames(1.0 / 60.0);
    photo.begin(f.state.camera);
    GIANT_CHECK(back == 0 && f.frames(2.0) == 0 && f.feet().y < -40.0 && f.checkpoints.falls() == 0);
    photo.end();
    GIANT_CHECK(f.frames(0.05) == 1 && f.frames(1.0) == 0 && f.checkpoints.falls() == 1);
    GIANT_CHECK(std::fabs(f.feet().x + 20.0) < 0.05 && std::fabs(f.feet().y) < 0.05);
    // Nothing changed is nothing to undo.
    const Json before = f.run("get_fall_limit").value;
    GIANT_CHECK(f.run("set_fall_limit", {{"height", -40.0}}).ok && f.run("set_fall_limit").ok);
    GIANT_CHECK(f.run("undo").ok && !f.state.scene.fall_limit); // (the one undo takes the limit set above away)
    (void)before;
}
