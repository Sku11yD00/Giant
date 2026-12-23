// Checkpoints and respawn: set while playing (where the player stands, or a
// place given), told apart by name, forgotten when play stops; respawn puts
// the player back at the checkpoint, else the world's start, else where
// play began; refused when not playing.
#include "../src/checkpoint_state.h"
#include "../src/editor_commands.h"
#include "../src/key_binds.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"

#include "giant_test.h"

#include <cmath>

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
