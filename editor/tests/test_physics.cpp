// Physics in the editor: entities with bodies, simulating like a play
// button (things fall and rest; stopping puts them back), raycasts.
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"
#include "../src/physics_state.h"
#include "../src/play_state.h"
#include "../src/lakes_filling.h"
#include "../src/particle_world.h"
#include "../src/water_wake.h"

#include "giant_test.h"

#include <cmath>
#include <optional>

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
        register_water_commands(commands, state);
        register_terrain_commands(commands, state);
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) {
        return commands.execute(name, args, {});
    }
    world::EntityId create(const Json& args) {
        const ai::CommandResult r = run("create_entity", args);
        GIANT_CHECK(r.ok);
        return r.ok ? r.value["id"].get<world::EntityId>() : 0;
    }
    // Where it is drawn: where simulating moved it, or where the scene has it.
    DVec3 at(world::EntityId id) {
        const Json e = run("get_entity", {{"id", id}}).value;
        const Json& p = e.contains("simulated") ? e["simulated"]["position"] : e["position"];
        return {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
    }
    double y(world::EntityId id) { return at(id).y; }
};

} // namespace

GIANT_TEST("physics commands: get_physics tells of the water that moves") {
    Fixture f;
    // None to tell of (a test, a tool without it).
    GIANT_CHECK(f.run("get_physics").value["moving_water"].is_null());
    WaterWake wake;
    LakesFilling filling;
    f.state.water_wake = &wake;
    f.state.lakes_filling = &filling;
    const Json told = f.run("get_physics").value["moving_water"];
    GIANT_CHECK(told["awake"] == false && told["wakes"] == 0 && told["still_seconds"] == 0.0 && told["mud"] == 0.0);
    GIANT_CHECK(told["running"].is_null() && told["river_below"].is_null() && told["lakes_left"] == 0 && told["dents_outside"] == 0);
    GIANT_CHECK(told["slumps"] == 0 && told["carves"] == 0 && told["filling"] == 0 && told["raises"] == 0);
    f.state.water_wake = nullptr;
    f.state.lakes_filling = nullptr;
    // The frame's own of it (get_render_settings): the steps it took, its window's cells, behind or not.
    Json sim = f.run("get_render_settings").value["last_frame"]["water"]["sim"];
    GIANT_CHECK(sim["steps"] == 0 && sim["cells"] == 0 && sim["behind"] == false);
    f.state.scene_stats.water_sim_steps = 3;
    f.state.scene_stats.water_sim_cells = 16384;
    f.state.scene_stats.water_sim_behind = true;
    sim = f.run("get_render_settings").value["last_frame"]["water"]["sim"];
    GIANT_CHECK(sim["steps"] == 3 && sim["cells"] == 16384 && sim["behind"] == true);
}

GIANT_TEST("physics commands: a cube falls and rests, stopping puts it back, edits follow") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId cube =
        f.create({{"shape", "cube"}, {"position", {0, 5, 0}}, {"body", "dynamic"}, {"mass", 10}});
    GIANT_CHECK(f.run("get_entity", {{"id", cube}}).value["body"] == "dynamic");
    // Not simulating: nothing to step.
    GIANT_CHECK(!f.run("step_physics", {{"seconds", 1}}).ok);
    // (The clock moving on while simulating is asked for with it, each time, and only with `on`.)
    GIANT_CHECK(f.run("simulate", {{"on", true}, {"clock", true}}).value["clock"] == true && f.state.simulate_clock);
    GIANT_CHECK(!f.run("simulate", {{"on", false}, {"clock", true}}).ok && f.run("get_physics").value["simulating"] == true);
    GIANT_CHECK(f.state.clock_runs(false, true) && f.state.clock_runs(true, false) && !f.state.clock_runs(false, false));
    // Stopping forgets it: simulating started again some other way (a loaded game) does not run the clock unasked.
    GIANT_CHECK(f.run("simulate", {{"on", false}, {"clock", false}}).value["clock"] == false && !f.state.clock_runs(false, true));
    GIANT_CHECK(f.run("simulate", {{"on", true}, {"clock", true}}).ok && f.run("simulate", {{"on", false}}).ok && !f.state.simulate_clock);
    ai::CommandResult r = f.run("simulate", {{"on", true}});
    GIANT_CHECK(r.ok && r.value["simulating"] == true && r.value["clock"] == false && !f.state.simulate_clock);
    r = f.run("step_physics", {{"seconds", 3}});
    GIANT_CHECK(r.ok && r.value["stepped"] == 180 && r.value["entity_bodies"] == 2 && r.value["dynamic_bodies"] == 1);
    GIANT_CHECK(std::fabs(f.y(cube) - 0.5) < 0.03 && r.value["moved"] == 1);
    // The scene keeps where it was put: nothing to undo or save from it.
    GIANT_CHECK(f.state.scene.find(cube)->transform.position == DVec3(0.0, 5.0, 0.0));
    // An edit while simulating: put there, falls from there.
    GIANT_CHECK(f.run("set_entity", {{"id", cube}, {"position", {10, 8, 0}}}).ok);
    GIANT_CHECK(f.at(cube) == DVec3(10.0, 8.0, 0.0));
    GIANT_CHECK(f.run("step_physics", {{"seconds", 3}}).ok);
    GIANT_CHECK(std::fabs(f.y(cube) - 0.5) < 0.03 && std::fabs(f.at(cube).x - 10.0) < 0.05);
    // Stopping: drawn where the scene has it (the edit's place).
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.at(cube) == DVec3(10.0, 8.0, 0.0) && f.run("get_physics").value["moved"] == 0);
    GIANT_CHECK(f.run("get_physics").value["simulating"] == false);
    GIANT_CHECK(f.run("undo").ok && f.at(cube) == DVec3(0.0, 5.0, 0.0));
}

GIANT_TEST("physics commands: undo, new entities and saving while simulating keep where things were put") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId cube = f.create({{"shape", "cube"}, {"position", {0, 5, 0}}, {"body", "dynamic"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 0.5}}).ok);
    GIANT_CHECK(f.y(cube) < 4.5 && f.y(cube) > 1.0); // falling
    // A colour change mid-fall, then stop, then undo: back where it was put.
    GIANT_CHECK(f.run("set_entity", {{"id", cube}, {"base_color", {1, 0, 0}}}).ok);
    const world::EntityId late = f.create({{"shape", "sphere"}, {"position", {5, 6, 0}}, {"body", "dynamic"}});
    GIANT_CHECK(f.run("step_physics", {{"seconds", 3}}).ok && std::fabs(f.y(late) - 0.5) < 0.03);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    GIANT_CHECK(f.at(late) == DVec3(5.0, 6.0, 0.0)); // one added meanwhile goes back too
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok);
    GIANT_CHECK(f.at(cube) == DVec3(0.0, 5.0, 0.0));
    // Saved while simulating: where things were put.
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 3}}).ok);
    const std::string text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded));
    bool found = false;
    for (const world::Entity& e : loaded.entities()) {
        if (e.body == world::BodyKind::dynamic) found = found || e.transform.position == DVec3(0.0, 5.0, 0.0);
    }
    GIANT_CHECK(found);
}

GIANT_TEST("physics commands: a support taken away lets what rested on it fall") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId table = f.create({{"shape", "cube"}, {"position", {0, 1, 0}}, {"scale", {2, 2, 2}}});
    const world::EntityId crate = f.create({{"shape", "cube"}, {"position", {0, 2.5, 0}}, {"body", "dynamic"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok && f.run("step_physics", {{"seconds", 4}}).ok);
    GIANT_CHECK(std::fabs(f.y(crate) - 2.5) < 0.03 && f.run("get_physics").value["active"] == 0);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {table}}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2}}).ok && std::fabs(f.y(crate) - 0.5) < 0.03);
}

GIANT_TEST("physics commands: raycasts hit entities, miss past max_distance") {
    Fixture f;
    const world::EntityId box = f.create({{"shape", "cube"}, {"position", {0, 10, 0}}, {"scale", {2, 2, 2}}});
    ai::CommandResult r = f.run("raycast", {{"origin", {0, 100, 0}}, {"direction", {0, -2, 0}}});
    GIANT_CHECK(r.ok && r.value["hit"] == true && r.value["entity"] == box);
    GIANT_CHECK(std::fabs(r.value["point"][1].get<double>() - 11.0) < 0.01 && std::fabs(r.value["distance"].get<double>() - 89.0) < 0.01);
    GIANT_CHECK(r.value["normal"][1].get<double>() > 0.99);
    r = f.run("raycast", {{"origin", {0, 100, 0}}, {"direction", {0, -1, 0}}, {"max_distance", 50}});
    GIANT_CHECK(r.ok && r.value["hit"] == false);
    GIANT_CHECK(!f.run("raycast", {{"origin", {0, 100, 0}}, {"direction", {0, 0, 0}}}).ok);
    // Body none: rays pass through.
    GIANT_CHECK(f.run("set_entity", {{"id", box}, {"body", "none"}}).ok);
    r = f.run("raycast", {{"origin", {0, 100, 0}}, {"direction", {0, -1, 0}}, {"max_distance", 95}});
    GIANT_CHECK(r.ok && r.value["hit"] == false);
    GIANT_CHECK(f.run("get_physics").value["not_colliding"] == 1);
}

namespace {
DVec3 triple(const Json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }
} // namespace

GIANT_TEST("play commands: the player stands under the camera, walks where it looks, stops and gives the camera back") {
    Fixture f;
    const world::EntityId plane = f.create({{"shape", "plane"}, {"scale", {200, 1, 200}}});
    // A crate to push, a wall, a step.
    const world::EntityId crate =
        f.create({{"shape", "cube"}, {"position", {0, 0.5, -20}}, {"body", "dynamic"}, {"mass", 20}});
    const world::EntityId step = f.create({{"shape", "cube"}, {"position", {10, 0.15, 0}}, {"scale", {4, 0.3, 4}}});
    GIANT_CHECK(!f.run("set_player_input", {{"forward", 1}}).ok); // not playing
    GIANT_CHECK(!f.run("step_player", {{"seconds", 1}}).ok);
    f.state.camera.position = {0.0, 10.0, 0.0};
    f.state.camera.yaw_degrees = 0.0f; // looking down -z, at the crate
    f.state.camera.pitch_degrees = -30.0f;
    const EditorCamera before = f.state.camera;
    ai::CommandResult r = f.run("play", {{"on", true}});
    GIANT_CHECK(r.ok && r.value["playing"] == true && f.physics.simulating());
    // On the plane under the camera, eyes 1.65 m up.
    GIANT_CHECK(std::fabs(triple(r.value["position"]).y) < 0.05 && std::fabs(f.state.camera.position.y - 1.65) < 0.06);
    r = f.run("step_player", {{"seconds", 0.5}});
    GIANT_CHECK(r.ok && r.value["on_ground"] == true && r.value["standing_on"] == plane);
    // Rays hit the player.
    r = f.run("raycast", {{"origin", {0, 5, 0}}, {"direction", {0, -1, 0}}});
    GIANT_CHECK(r.ok && r.value["player"] == true);
    // Walking forward 4 m/s for 3 s: 12 m down -z.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}}).ok);
    r = f.run("step_player", {{"seconds", 3}});
    DVec3 p = triple(r.value["position"]);
    GIANT_CHECK(r.ok && std::fabs(p.z + 12.0) < 0.3 && std::fabs(p.x) < 0.05);
    // On into the crate: pushed along.
    r = f.run("step_player", {{"seconds", 4}});
    GIANT_CHECK(f.at(crate).z < -21.0);
    // Again from beside the step, looking down +x (yaw -90): up it.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.state.camera.position = {6.0, 3.0, 0.0};
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"yaw", -90}, {"forward", 1}}).ok);
    r = f.run("step_player", {{"seconds", 1.25}});
    p = triple(r.value["position"]);
    GIANT_CHECK(p.x > 9.0 && p.x < 11.5 && std::fabs(p.y - 0.3) < 0.03 && r.value["standing_on"] == step);
    // A jump: up about 1.3 m.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0}, {"jump", true}}).ok);
    double top = 0.0;
    for (int i = 0; i < 40; ++i) top = std::max(top, triple(f.run("step_player", {{"seconds", 1.0 / 60.0}}).value["position"]).y);
    GIANT_CHECK(top > 1.4 && top < 1.75);
    // Fast travel: put on what is under the point given, wherever it was and however it moved
    // (in the air here, mid-jump), standing still, looking the way told; the camera goes with it.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}, {"jump", true}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.2}}).ok);
    r = f.run("travel_player", {{"position", {-60.0, 25.0, 70.0}}, {"yaw", 180}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.ok && std::fabs(p.x + 60.0) < 0.01 && std::fabs(p.z - 70.0) < 0.01 && std::fabs(p.y) < 0.05);
    GIANT_CHECK(r.value["yaw"] == 180.0 && length(triple(r.value["velocity"])) < 1e-6);
    GIANT_CHECK(std::fabs(f.state.camera.position.x + 60.0) < 0.01 && std::fabs(f.state.camera.position.y - 1.65) < 0.06);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0}}).ok);
    r = f.run("step_player", {{"seconds", 0.5}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["on_ground"] == true && r.value["standing_on"] == plane && std::fabs(p.x + 60.0) < 0.05);
    // To where the world is still coming in (far off, behind a loading screen or round a view
    // that jumped): held at the point, however long, and put down once it is in.
    f.play.world_coming = true;
    r = f.run("travel_player", {{"position", {-40.0, 25.0, 70.0}}});
    GIANT_CHECK(r.ok && f.play.travelling());
    r = f.run("step_player", {{"seconds", 8.0}});
    GIANT_CHECK(r.value["waiting_for_ground"] == true && f.play.travelling() && std::fabs(triple(r.value["position"]).x + 40.0) < 0.01);
    f.play.world_coming = false;
    r = f.run("step_player", {{"seconds", 0.5}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["waiting_for_ground"] == false && !f.play.travelling() && r.value["on_ground"] == true &&
                std::fabs(p.x + 40.0) < 0.05 && std::fabs(p.y) < 0.05);
    // (Or at once, by whoever knows it is in: a loading screen.)
    f.play.world_coming = true;
    GIANT_CHECK(f.run("travel_player", {{"position", {-60.0, 25.0, 70.0}}}).ok && f.play.travelling());
    f.play.land(f.state.scene, f.state.camera);
    GIANT_CHECK(!f.play.travelling() && !f.play.waiting_for_ground() && std::fabs(f.state.camera.position.y - 1.65) < 0.06);
    f.play.world_coming = false;
    r = f.run("step_player", {{"seconds", 0.5}});
    GIANT_CHECK(r.value["on_ground"] == true && std::fabs(triple(r.value["position"]).x + 60.0) < 0.05);
    // (Not a place: refused, the player where it was.)
    GIANT_CHECK(!f.run("travel_player", {{"position", {1e9, 0.0, 0.0}}}).ok);
    GIANT_CHECK(!f.run("travel_player", {{"position", {k_world_reach + 1.0, 0.0, 0.0}}}).ok);
    GIANT_CHECK(std::fabs(triple(f.run("get_player").value["position"]).x + 60.0) < 0.05);
    // Stopping: the camera back, simulating as it was (off), the scene untouched.
    r = f.run("play", {{"on", false}});
    GIANT_CHECK(r.ok && r.value["playing"] == false && !f.physics.simulating());
    GIANT_CHECK(!f.run("travel_player", {{"position", {0.0, 5.0, 0.0}}}).ok); // not playing
    GIANT_CHECK(f.state.camera.position == DVec3(6.0, 3.0, 0.0) && f.state.camera.pitch_degrees == before.pitch_degrees);
    GIANT_CHECK(f.at(crate) == DVec3(0.0, 0.5, -20.0) && f.physics.world().characters() == 0);
    GIANT_CHECK(f.run("get_player").value["playing"] == false);
}

GIANT_TEST("play commands: a world's player start is set from the view or by numbers, read, undone and cleared") {
    Fixture f;
    ai::CommandResult r = f.run("get_player_start");
    GIANT_CHECK(r.ok && r.value["set"] == false && !r.value.contains("position"));
    // From the view as it is.
    f.state.camera.position = {12.0, 3.0, -7.5};
    f.state.camera.yaw_degrees = 200.0f;
    r = f.run("set_player_start");
    GIANT_CHECK(r.ok && r.value["set"] == true && triple(r.value["position"]) == DVec3(12.0, 3.0, -7.5) && r.value["yaw"] == -160.0);
    GIANT_CHECK(r.value["ground"].is_null()); // (no terrain here)
    GIANT_CHECK(f.state.scene.player_start && f.state.scene.player_start->yaw_degrees == -160.0f);
    // By numbers; what is left out is the view's.
    r = f.run("set_player_start", {{"position", {100.0, 50.0, 200.0}}, {"yaw", 90}});
    GIANT_CHECK(r.ok && triple(r.value["position"]) == DVec3(100.0, 50.0, 200.0) && r.value["yaw"] == 90.0);
    GIANT_CHECK(f.run("get_player_start").value == r.value);
    // (A yaw is kept within half a turn either way; one past two turns is refused.)
    GIANT_CHECK(f.run("set_player_start", {{"yaw", 540}}).value["yaw"] == -180.0 && f.run("undo").ok);
    GIANT_CHECK(!f.run("set_player_start", {{"yaw", 900}}).ok);
    // Undone and done again; cleared; refused when it is no place, or cleared and set at once.
    GIANT_CHECK(f.run("undo").ok && f.state.scene.player_start->position == DVec3(12.0, 3.0, -7.5));
    GIANT_CHECK(f.run("redo").ok && f.state.scene.player_start->position == DVec3(100.0, 50.0, 200.0));
    GIANT_CHECK(!f.run("set_player_start", {{"position", {1e9, 0.0, 0.0}}}).ok);
    // (As far out as the world reaches, and no farther.)
    GIANT_CHECK(!f.run("set_player_start", {{"position", {k_world_reach + 1.0, 0.0, 0.0}}}).ok);
    GIANT_CHECK(f.run("set_player_start", {{"position", {9.0e7, 50.0, -9.0e7}}}).ok &&
                f.state.scene.player_start->position == DVec3(9.0e7, 50.0, -9.0e7) && f.run("undo").ok);
    GIANT_CHECK(!f.run("set_player_start", {{"clear", true}, {"yaw", 3}}).ok);
    GIANT_CHECK(f.state.scene.player_start->position == DVec3(100.0, 50.0, 200.0));
    r = f.run("set_player_start", {{"clear", true}});
    GIANT_CHECK(r.ok && r.value["set"] == false && !f.state.scene.player_start);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.player_start.has_value());
    // The ground there, where there is terrain.
    GIANT_CHECK(f.run("create_terrain", {{"from", {-60, -60}}, {"to", {60, 60}}, {"height", 20}}).ok);
    r = f.run("set_player_start", {{"position", {3.0, 25.0, 8.0}}});
    GIANT_CHECK(r.ok && std::fabs(r.value["ground"].get<double>() - 20.0) < 0.01);
    // While playing, the view is the player's eyes: where it stands is where a game begins.
    f.state.camera.position = {10.0, 30.0, -4.0};
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    r = f.run("step_player", {{"seconds", 1.0}});
    for (int i = 0; i < 8 && r.value["waiting_for_ground"] == true; ++i) r = f.run("step_player", {{"seconds", 1.0}});
    r = f.run("set_player_start");
    GIANT_CHECK(r.ok && std::fabs(triple(r.value["position"]).x - 10.0) < 0.05 && std::fabs(triple(r.value["position"]).y - 21.65) < 0.1);
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
}

GIANT_TEST("play commands: begun from a view under the ground, the player stands on the ground over it") {
    Fixture f;
    GIANT_CHECK(f.run("create_terrain", {{"from", {-60, -60}}, {"to", {60, 60}}, {"height", 20}}).ok);
    f.state.camera.position = {3.0, 2.0, 8.0}; // 18 m under it (a view never set for this world)
    ai::CommandResult r = f.run("play", {{"on", true}});
    GIANT_CHECK(r.ok && r.value["playing"] == true);
    for (int i = 0; i < 8 && r.value["waiting_for_ground"] == true; ++i) r = f.run("step_player", {{"seconds", 1.0}});
    r = f.run("step_player", {{"seconds", 1.0}});
    const DVec3 p = triple(r.value["position"]);
    GIANT_CHECK(std::fabs(p.y - 20.0) < 0.1 && std::fabs(p.x - 3.0) < 0.05 && std::fabs(p.z - 8.0) < 0.05);
    GIANT_CHECK(r.value["on_ground"] == true);
    // A view over the ground is as it was: the player under it, on the ground.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.state.camera.position = {3.0, 60.0, 8.0};
    r = f.run("play", {{"on", true}});
    for (int i = 0; i < 8 && r.value["waiting_for_ground"] == true; ++i) r = f.run("step_player", {{"seconds", 1.0}});
    r = f.run("step_player", {{"seconds", 1.0}});
    GIANT_CHECK(std::fabs(triple(r.value["position"]).y - 20.0) < 0.1 && r.value["on_ground"] == true);
    // A view under the ground with a floor under it (a cellar): the player stands on that floor, as ever.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    f.create({{"shape", "cube"}, {"position", {3, 4.5, 8}}, {"scale", {6, 1, 6}}}); // its top at 5 m
    f.state.camera.position = {3.0, 7.0, 8.0};
    r = f.run("play", {{"on", true}});
    for (int i = 0; i < 8 && r.value["waiting_for_ground"] == true; ++i) r = f.run("step_player", {{"seconds", 1.0}});
    r = f.run("step_player", {{"seconds", 1.0}});
    GIANT_CHECK(std::fabs(triple(r.value["position"]).y - 5.0) < 0.1 && r.value["on_ground"] == true);
}

GIANT_TEST("play commands: the player climbs a wall and onto its top; an entity carries it; crates are pushed, not climbed") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {200, 1, 200}}});
    // A 4 m wall block, its face at z = -2.5, its top y = 4, 4 m deep.
    const world::EntityId wall = f.create({{"shape", "cube"}, {"position", {0, 2, -4.5}}, {"scale", {6, 4, 4}}});
    f.state.camera.position = {0.0, 10.0, 0.0};
    f.state.camera.yaw_degrees = 0.0f; // looking down -z, at the wall
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    ai::CommandResult r = f.run("step_player", {{"seconds", 0.3}});
    GIANT_CHECK(r.value["climbing"] == false && r.value["input"]["climb"] == true && r.value["wall"].is_null());
    GIANT_CHECK(r.value["carried_by"].is_null());
    // Into it: up it.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}}).ok);
    r = f.run("step_player", {{"seconds", 1.5}});
    DVec3 p = triple(r.value["position"]);
    GIANT_CHECK(r.value["climbing"] == true && r.value["wall"] == wall && p.y > 1.0 && p.y < 3.0 && p.z > -2.3);
    // On over the top, standing on it.
    r = f.run("step_player", {{"seconds", 1.5}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["climbing"] == false && r.value["mantling"] == false && r.value["standing_on"] == wall);
    GIANT_CHECK(std::fabs(p.y - 4.0) < 0.05 && p.z < -2.6);
    // Told not to climb, it stops at the wall.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}, {"climb", false}}).ok);
    r = f.run("step_player", {{"seconds", 2}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["climbing"] == false && std::fabs(p.y) < 0.05 && p.z < -2.0); // at the wall
    GIANT_CHECK(r.value["input"]["climb"] == false);
    // A crate walked into is pushed, never climbed.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    const world::EntityId crate =
        f.create({{"shape", "cube"}, {"position", {30, 0.75, -3}}, {"scale", {1.5, 1.5, 1.5}}, {"body", "dynamic"}, {"mass", 20}});
    f.state.camera.position = {30.0, 10.0, 0.0};
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    GIANT_CHECK(f.run("set_player_input", {{"forward", 1}}).ok);
    r = f.run("step_player", {{"seconds", 3}});
    GIANT_CHECK(r.value["climbing"] == false && std::fabs(triple(r.value["position"]).y) < 0.05 && f.at(crate).z < -4.0);
    // Carried: a platform it stands on, lifted 10 m (put there at once), takes it along.
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    const world::EntityId platform =
        f.create({{"shape", "cube"}, {"position", {-30, 0.25, 0}}, {"scale", {2, 0.5, 2}}});
    f.state.camera.position = {-30.0, 10.0, 0.0};
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.3}}).value["standing_on"] == platform);
    GIANT_CHECK(!f.run("carry_player").ok);                                          // neither
    GIANT_CHECK(!f.run("carry_player", {{"entity", platform}, {"release", true}}).ok); // both
    GIANT_CHECK(!f.run("carry_player", {{"entity", 999999}}).ok);                    // no such entity
    r = f.run("carry_player", {{"entity", platform}});
    GIANT_CHECK(r.ok && r.value["carried_by"] == platform);
    GIANT_CHECK(f.run("set_entity", {{"id", platform}, {"position", {-30, 10.25, 0}}}).ok);
    r = f.run("step_player", {{"seconds", 0.1}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["carried_by"] == platform && std::fabs(p.y - 10.5) < 0.05 && std::fabs(p.x + 30.0) < 0.05);
    // Carried away sideways (put there at once), then let go: it falls.
    GIANT_CHECK(f.run("set_entity", {{"id", platform}, {"position", {-40, 10.25, 0}}}).ok);
    r = f.run("step_player", {{"seconds", 0.1}});
    GIANT_CHECK(std::fabs(triple(r.value["position"]).x + 40.0) < 0.05);
    GIANT_CHECK(f.run("set_entity", {{"id", platform}, {"position", {-30, 0.25, 0}}}).ok); // out from under it
    r = f.run("carry_player", {{"release", true}});
    GIANT_CHECK(r.ok && r.value["carried_by"].is_null());
    r = f.run("step_player", {{"seconds", 3}});
    p = triple(r.value["position"]);
    GIANT_CHECK(r.value["on_ground"] == true && std::fabs(p.y) < 0.05 && std::fabs(p.x + 40.0) < 0.05);
    // Carried again (it need not stand on what carries it), the platform removed: let go.
    GIANT_CHECK(f.run("carry_player", {{"entity", platform}}).value["carried_by"] == platform);
    GIANT_CHECK(f.run("delete_entities", {{"ids", {platform}}}).ok);
    r = f.run("step_player", {{"seconds", 0.1}});
    GIANT_CHECK(r.value["carried_by"].is_null());
    GIANT_CHECK(f.run("play", {{"on", false}}).ok);
    GIANT_CHECK(!f.run("carry_player", {{"release", true}}).ok); // not playing
}

GIANT_TEST("play commands: Esc stops, a new scene stops, simulate off stops; simulating kept as it was") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    f.state.camera.position = {0.0, 3.0, 0.0};
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("play", {{"on", true}}).ok && f.play.playing());
    GIANT_CHECK(!f.run("set_camera", {{"position", {0, 50, 0}}}).ok); // the camera is the player's eyes
    // Esc, then the next frame's step stops it; simulating stays on (it was on).
    platform::InputEvent esc;
    esc.type = platform::InputEvent::Type::key;
    esc.key = platform::Key::escape;
    esc.down = true;
    f.play.handle_input({esc}, false);
    GIANT_CHECK(!f.play.before_step(f.state.scene, f.state.camera, f.state.scene_generation, 0.0));
    GIANT_CHECK(!f.play.playing() && f.physics.simulating() && f.state.camera.position == DVec3(0.0, 3.0, 0.0));
    // The keys walk it; a key let go stops it.
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    platform::InputEvent w;
    w.type = platform::InputEvent::Type::key;
    w.key = platform::Key::w;
    w.down = true;
    f.play.handle_input({w}, false);
    GIANT_CHECK(f.play.input().forward == 1.0f);
    w.down = false;
    f.play.handle_input({w}, true); // a release counts even over a panel
    GIANT_CHECK(f.play.input().forward == 0.0f);
    // Mouse look turns it.
    platform::InputEvent move;
    move.type = platform::InputEvent::Type::mouse_move;
    move.dx = 100.0f;
    const float yaw = f.play.yaw();
    f.play.handle_input({move}, false);
    GIANT_CHECK(f.play.yaw() < yaw - 10.0f);
    // A new scene: stops on the next step.
    GIANT_CHECK(f.run("new_scene").ok);
    GIANT_CHECK(f.run("step_player", {{"seconds", 0.1}}).ok && !f.play.playing());
    // simulate off while playing stops play.
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    GIANT_CHECK(f.run("play", {{"on", true}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && !f.play.playing() && !f.physics.simulating());
}

GIANT_TEST("breakage commands: a breakable house, an impact knocks a wall out, stopping mends it; saved and undone") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const Json wall_x = {{"shape", "cube"}, {"position", {1.9, 1.5, 0}}, {"scale", {0.2, 3, 3.6}}};
    const Json wall_w = {{"shape", "cube"}, {"position", {-1.9, 1.5, 0}}, {"scale", {0.2, 3, 3.6}}};
    const Json roof = {{"shape", "cube"}, {"position", {0, 3.1, 0}}, {"scale", {4.2, 0.2, 4}}};
    ai::CommandResult r = f.run("create_kit", {{"name", "hut"}, {"pieces", {wall_x, wall_w, roof}}});
    GIANT_CHECK(r.ok);
    const world::EntityId hut = f.create({{"kit", "hut"}, {"position", {0, 0, 0}}});
    GIANT_CHECK(f.run("get_kit", {{"name", "hut"}}).value["breakable"] == false);
    // Not breakable yet: an impact loosens nothing. Not simulating: refused.
    GIANT_CHECK(!f.run("impact", {{"point", {2.3, 1.5, 0}}, {"radius", 1}, {"impulse", 1e5}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    r = f.run("impact", {{"point", {2.3, 1.5, 0}}, {"radius", 1}, {"impulse", 1e5}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 0);
    // (Never weighed: a roof on one wall would topple off it, and this is about what holds what up.)
    r = f.run("set_kit_breakable", {{"name", "hut"}, {"breakable", true}, {"strength", 2000}, {"hold", 0}});
    GIANT_CHECK(r.ok && r.value["strength"] == 2000.0);
    // The east wall out: the roof still on the west wall.
    r = f.run("impact", {{"point", {2.3, 1.5, 0}}, {"radius", 0.5}, {"impulse", 8000}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 1 && r.value["broken_kits"] == 1 && r.value["loose_pieces"] == 1);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 2}}).ok);
    // Then the west: the roof comes down with it.
    r = f.run("impact", {{"point", {-2.3, 1.5, 0}}, {"radius", 0.5}, {"impulse", 8000}});
    GIANT_CHECK(r.ok && r.value["loosened"] == 2 && r.value["loose_pieces"] == 3);
    GIANT_CHECK(f.physics.piece_poses().count(hut) == 1 && f.physics.piece_poses().at(hut).size() == 3);
    // The scene keeps the kit where it was put: saving is untouched by the break.
    GIANT_CHECK(f.state.scene.find(hut)->transform.position == DVec3(0.0, 0.0, 0.0));
    const std::string text = world::save_scene(f.state.scene);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(text, loaded) && loaded.find_kit("hut") != nullptr &&
                loaded.find_kit("hut")->breakable && loaded.find_kit("hut")->strength == 2000.0f);
    // Stopping: whole again.
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    r = f.run("get_physics");
    GIANT_CHECK(r.value["broken_kits"] == 0 && r.value["loose_pieces"] == 0 && f.physics.piece_poses().empty());
    r = f.run("raycast", {{"origin", {0, 10, 0}}, {"direction", {0, -1, 0}}});
    GIANT_CHECK(r.ok && r.value["entity"] == hut && std::fabs(r.value["point"][1].get<double>() - 3.2) < 0.01);
    // Undo the breakable setting.
    GIANT_CHECK(f.run("undo").ok && !f.state.scene.find_kit("hut")->breakable);
}

GIANT_TEST("breakage commands: how much a kit bends is set, read, saved, kept when it is made again, and undone") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    // A slab let into a wall's face, propped at its far end.
    const Json pieces = {{{"shape", "cube"}, {"position", {-0.25, 2.5, 0}}, {"scale", {0.5, 5, 2}}, {"surface", "concrete"}},
                         {{"shape", "cube"}, {"position", {1.5, 3, 0}}, {"scale", {3, 0.2, 2}}, {"surface", "concrete"}},
                         {{"shape", "cube"}, {"position", {2.8, 1.45, 0}}, {"scale", {0.2, 2.9, 0.2}}, {"surface", "concrete"}}};
    GIANT_CHECK(f.run("create_kit", {{"name", "ledge"}, {"pieces", pieces}, {"breakable", true}}).ok);
    f.create({{"kit", "ledge"}, {"position", {0, 0, 0}}});
    const auto bend = [&f] { return f.state.scene.find_kit("ledge")->bend; };
    GIANT_CHECK(bend() == 1.0f);
    const auto broken = [&f] {
        GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
        GIANT_CHECK(f.run("impact", {{"point", {3.2, 0.8, 0}}, {"radius", 0.7}, {"impulse", 20000}}).ok);
        GIANT_CHECK(f.run("step_physics", {{"seconds", 3}}).ok);
        const ai::CommandResult r = f.run("get_physics");
        const u32 bends = r.value["bends"].get<u32>();
        GIANT_CHECK(r.value["loose_pieces"].get<u32>() + r.value["rubble"].get<u32>() == 2);
        GIANT_CHECK(f.run("simulate", {{"on", false}}).ok && f.run("get_physics").value["bends"] == 0);
        return bends;
    };
    GIANT_CHECK(broken() == 1);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "ledge"}, {"breakable", true}, {"bend", 0}}).ok && bend() == 0.0f);
    GIANT_CHECK(broken() == 0);
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "ledge"}, {"breakable", true}, {"bend", 2.5}}).ok && bend() == 2.5f);
    GIANT_CHECK(f.run("get_kit", {{"name", "ledge"}}).value["bend"] == 2.5);
    GIANT_CHECK(!f.run("set_kit_breakable", {{"name", "ledge"}, {"breakable", true}, {"bend", -1}}).ok);
    GIANT_CHECK(!f.run("set_kit_breakable", {{"name", "ledge"}, {"breakable", true}, {"bend", 11}}).ok && bend() == 2.5f);
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded) && loaded.find_kit("ledge")->bend == 2.5f);
    GIANT_CHECK(f.run("create_kit", {{"name", "ledge"}, {"pieces", pieces}, {"breakable", true}, {"replace", true}}).ok && bend() == 2.5f);
    GIANT_CHECK(f.run("undo").ok && f.run("undo").ok && bend() == 0.0f);
}

GIANT_TEST("ballistics commands: shots go through wood, stop in concrete, push crates and shoot out kit pieces") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {100, 1, 100}}});
    const world::EntityId board =
        f.create({{"shape", "cube"}, {"position", {5, 1, 0}}, {"scale", {0.1, 2, 2}}, {"surface", "wood"}});
    const world::EntityId block =
        f.create({{"shape", "cube"}, {"position", {10, 1, 0}}, {"scale", {1, 2, 2}}, {"surface", "concrete"}});
    GIANT_CHECK(f.run("get_entity", {{"id", board}}).value["surface"] == "wood");
    ai::CommandResult r = f.run("raycast", {{"origin", {0, 1, 0}}, {"direction", {1, 0, 0}}});
    GIANT_CHECK(r.ok && r.value["entity"] == board && r.value["surface"] == "wood");
    r = f.run("raycast", {{"origin", {0, 5, 0}}, {"direction", {0, -1, 0}}});
    GIANT_CHECK(r.ok && r.value["surface"] == "standard"); // the plane: an entity, as it is set
    // Not simulating: only a resolved shot, and it only reports.
    const Json pistol = {{"origin", {0, 1, 0}}, {"direction", {1, 0, 0}}, {"speed", 360}, {"mass", 0.008}};
    GIANT_CHECK(!f.run("fire", pistol).ok);
    Json resolved = pistol;
    resolved["resolve"] = true;
    r = f.run("fire", resolved);
    GIANT_CHECK(r.ok && r.value["hits"].size() == 2);
    if (r.ok && r.value["hits"].size() == 2) {
        const Json& h = r.value["hits"];
        GIANT_CHECK(h[0]["entity"] == board && h[0]["outcome"] == "passed" && h[0]["surface"] == "wood");
        GIANT_CHECK(h[1]["entity"] == block && h[1]["outcome"] == "stopped" && h[1]["surface"] == "concrete");
        GIANT_CHECK(h[0]["speed_out"].get<double>() < h[0]["speed_in"].get<double>());
    }
    GIANT_CHECK(!f.run("fire", {{"origin", {0, 1, 0}}, {"direction", {0, 0, 0}}, {"resolve", true}}).ok);
    GIANT_CHECK(!f.run("fire", {{"origin", {0, 1, 0}}, {"direction", {1, 0, 0}}, {"mass", 0}, {"resolve", true}}).ok);

    // A crate is pushed by what it stops.
    const world::EntityId crate = f.create(
        {{"shape", "cube"}, {"position", {0, 0.5, 8}}, {"body", "dynamic"}, {"mass", 1}, {"surface", "metal"}});
    GIANT_CHECK(f.run("simulate", {{"on", true}}).ok);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 1}}).ok);
    const DVec3 before = f.at(crate);
    r = f.run("fire", {{"origin", {0, 0.5, 0}}, {"direction", {0, 0, 1}}, {"mass", 0.05}, {"speed", 600}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["hits"].size() == 1 && r.value["hits"][0]["entity"] == crate);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
    GIANT_CHECK(f.at(crate).z > before.z + 0.5);

    // A wooden hut wall worn through by shots: out once the energy left in it comes to its strength.
    const Json wall = {{"shape", "cube"}, {"position", {0, 1.5, 0}}, {"scale", {0.3, 3, 3}}, {"surface", "wood"}};
    const Json roof = {{"shape", "cube"}, {"position", {0, 3.1, 0}}, {"scale", {1, 0.2, 3}}, {"surface", "metal"}};
    GIANT_CHECK(f.run("create_kit", {{"name", "hut"}, {"pieces", {wall, roof}}}).ok);
    const world::EntityId hut = f.create({{"kit", "hut"}, {"position", {-20, 0, 0}}});
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "hut"}, {"breakable", true}, {"strength", 60}}).ok);
    const Json at_wall = {{"origin", {-25, 1.5, 0}}, {"direction", {1, 0, 0}}, {"speed", 360}, {"resolve", true}};
    r = f.run("fire", at_wall); // ~518 J stopped in 0.3 m of wood: 52 N s of wear, short of 60
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 1 && r.value["hits"][0]["entity"] == hut &&
                r.value["hits"][0]["piece"] == 0 && r.value["hits"][0]["outcome"] == "stopped" &&
                !r.value["hits"][0].contains("loosened"));
    r = f.run("fire", at_wall);
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 1 && r.value["hits"][0]["loosened"] == 2); // and the roof on it
    GIANT_CHECK(f.run("get_physics").value["loose_pieces"] == 2);
    // Through two panes of one building, 2 m apart: a hit on each, each its own piece and surface; a
    // shot that brings the first down still names the second.
    const Json pane_a = {{"shape", "cube"}, {"position", {0, 1, 0}}, {"scale", {0.02, 1, 1}}, {"surface", "glass"}};
    const Json pane_b = {{"shape", "cube"}, {"position", {2, 1, 0}}, {"scale", {0.02, 1, 1}}, {"surface", "glass"}};
    GIANT_CHECK(f.run("create_kit", {{"name", "panes"}, {"pieces", {pane_a, pane_b}}}).ok);
    const world::EntityId panes = f.create({{"kit", "panes"}, {"position", {-20, 0, 20}}});
    GIANT_CHECK(f.run("set_kit_breakable", {{"name", "panes"}, {"breakable", true}, {"strength", 0.3}}).ok);
    r = f.run("fire", {{"origin", {-25, 1, 20}}, {"direction", {1, 0, 0}}, {"resolve", true}});
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 2);
    if (r.ok && r.value["hits"].size() >= 2) {
        const Json& h = r.value["hits"];
        GIANT_CHECK(h[0]["entity"] == panes && h[0]["piece"] == 0 && h[0]["outcome"] == "passed" &&
                    h[0]["surface"] == "glass" && std::fabs(h[0]["thickness"].get<double>() - 0.02) < 0.005);
        GIANT_CHECK(h[1]["entity"] == panes && h[1]["piece"] == 1 && h[1]["outcome"] == "passed");
        GIANT_CHECK(h[0]["loosened"] == 2); // both shot out by the one batch (6 J each, 0.6 N s of wear)
    }

    // A bullet in flight: it hits in the steps, shown in get_ballistics.
    r = f.run("fire", {{"origin", {0, 1, 0}}, {"direction", {1, 0, 0}}});
    GIANT_CHECK(r.ok && r.value["bullet"].get<u32>() != 0);
    GIANT_CHECK(f.run("get_ballistics").value["flying"] == 1);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.1}}).ok);
    r = f.run("get_ballistics", {{"hits", 2}});
    GIANT_CHECK(r.ok && r.value["flying"] == 0 && r.value["recent_hits"].size() == 2);
    GIANT_CHECK(r.ok && r.value["recent_hits"][1]["entity"] == block && r.value["surfaces"]["wood"]["resistance"] == 3000.0);
    // Tuned: wood that takes almost nothing; a surface not known is refused.
    r = f.run("set_ballistics", {{"surfaces", {{"concrete", {{"resistance", 10}}}}}});
    GIANT_CHECK(r.ok && r.value["surfaces"]["concrete"]["resistance"] == 10.0);
    GIANT_CHECK(!f.run("set_ballistics", {{"surfaces", {{"steel", {{"resistance", 10}}}}}}).ok);
    GIANT_CHECK(!f.run("set_ballistics", {{"surfaces", {{"wood", {{"resistance", 0}}}}}}).ok);
    GIANT_CHECK(!f.run("set_ballistics", {{"surfaces", {{"wood", {{"hardness", 1}}}}}}).ok);
    r = f.run("fire", resolved);
    GIANT_CHECK(r.ok && r.value["hits"].size() >= 2 && r.value["hits"][1]["outcome"] == "passed");
    // Stopping: no bullets left, pieces back.
    GIANT_CHECK(f.run("fire", {{"origin", {0, 50, 0}}, {"direction", {0, 1, 0}}}).ok);
    GIANT_CHECK(f.run("simulate", {{"on", false}}).ok);
    r = f.run("get_ballistics");
    GIANT_CHECK(r.value["flying"] == 0 && f.run("get_physics").value["loose_pieces"] == 0);
}

GIANT_TEST("play commands: in the scene's water the player swims, dives and floats up; a light crate floats") {
    Fixture f;
    f.create({{"shape", "plane"}, {"scale", {200, 1, 200}}});
    const world::EntityId crate =
        f.create({{"shape", "cube"}, {"position", {6, 0.5, 0}}, {"body", "dynamic"}, {"mass", 300}});
    // The sea 3 m over the plane.
    GIANT_CHECK(f.run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 3.0}}).ok);
    f.state.camera.position = {0.0, 10.0, 0.0};
    ai::CommandResult r = f.run("play", {{"on", true}});
    GIANT_CHECK(r.ok);
    r = f.run("step_player", {{"seconds", 4}});
    // Floating, its feet swim_depth (1.3 m) under the surface.
    GIANT_CHECK(r.value["swimming"] == true && std::fabs(triple(r.value["position"]).y - 1.7) < 0.05);
    GIANT_CHECK(std::fabs(r.value["water_depth"].get<double>() - 1.3) < 0.05);
    // The crate (300 kg a cubic metre): afloat, 0.3 m of it under.
    GIANT_CHECK(std::fabs(f.y(crate) - 3.2) < 0.05);
    // Down (C): diving to the bottom; let be: back up.
    GIANT_CHECK(f.run("set_player_input", {{"up", -1}}).ok);
    r = f.run("step_player", {{"seconds", 2}});
    GIANT_CHECK(r.value["input"]["up"] == -1.0 && triple(r.value["position"]).y < 0.1);
    GIANT_CHECK(f.run("set_player_input", {{"up", 0}}).ok);
    r = f.run("step_player", {{"seconds", 5}});
    GIANT_CHECK(r.value["swimming"] == true && std::fabs(triple(r.value["position"]).y - 1.7) < 0.05);
    // The water lowered to 0.5 m (undoable edits followed): wading on the plane.
    GIANT_CHECK(f.run("set_water", {{"name", "sea"}, {"level", 0.5}}).ok);
    r = f.run("step_player", {{"seconds", 2}});
    GIANT_CHECK(r.value["swimming"] == false && r.value["on_ground"] == true);
    GIANT_CHECK(std::fabs(r.value["water_depth"].get<double>() - 0.5) < 0.05);
    // The crate (woken where the water was): floating lower, 0.3 m of it still under.
    GIANT_CHECK(std::fabs(f.y(crate) - 0.7) < 0.05);
    // Space and C held give up and down without taking over the rest of what it was told.
    GIANT_CHECK(f.run("set_player_input", {{"forward", 0.5}, {"climb", false}}).ok);
    platform::InputEvent space;
    space.type = platform::InputEvent::Type::key;
    space.key = platform::Key::space;
    space.down = true;
    f.play.handle_input({space}, false);
    GIANT_CHECK(f.play.input().up == 1.0f && f.play.input().forward == 0.5f && !f.play.input().climb);
    space.down = false;
    f.play.handle_input({space}, false);
    GIANT_CHECK(f.play.input().up == 0.0f && f.play.input().forward == 0.5f);
}

GIANT_TEST("physics: the physics keeps the scene's water while not simulating (heard while editing)") {
    Fixture f;
    GIANT_CHECK(f.run("create_water", {{"name", "sea"}, {"kind", "sea"}, {"level", 3.0}}).ok);
    GIANT_CHECK(!f.physics.simulating());
    f.physics.update(f.state.scene, world::SceneChanges{}, 1.0 / 60.0);
    std::optional<world::WaterHere> here = f.physics.world().water_at(10.0, -20.0);
    GIANT_CHECK(here && std::fabs(here->level - 3.0) < 0.5);
    // Edited: followed.
    GIANT_CHECK(f.run("set_water", {{"name", "sea"}, {"level", -4.0}}).ok);
    f.physics.update(f.state.scene, world::SceneChanges{}, 1.0 / 60.0);
    here = f.physics.world().water_at(10.0, -20.0);
    GIANT_CHECK(here && std::fabs(here->level + 4.0) < 0.5);
    // Removed: gone.
    GIANT_CHECK(f.run("remove_water", {{"name", "sea"}}).ok);
    f.physics.update(f.state.scene, world::SceneChanges{}, 1.0 / 60.0);
    GIANT_CHECK(!f.physics.world().water_at(10.0, -20.0));
}

GIANT_TEST("physics: lakes the stirred water left are the scene's while simulating, out of a save in between, "
           "and gone when it stops") {
    Fixture f;
    world::Water lake;
    lake.name = "lake";
    lake.level = 2.0f;
    lake.outline = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    f.state.scene.water.push_back(lake);
    world::Water pool = lake;
    pool.name = "lake pool 1";
    pool.outline = {{12, 0}, {20, 0}, {20, 8}, {12, 8}};
    world::Water same_name = pool;
    same_name.name = "lake"; // (taken: left out)
    // Not simulating: nothing.
    f.physics.leave_water(f.state.scene, {pool});
    GIANT_CHECK(f.state.scene.water.size() == 1 && f.physics.water_left().empty());
    f.physics.set_simulating(true);
    f.physics.leave_water(f.state.scene, {pool, same_name});
    GIANT_CHECK(f.state.scene.water.size() == 2 && f.state.scene.water[1] == pool);
    GIANT_CHECK(f.physics.water_left().size() == 1);
    {
        // A save in between holds the scene's own water only (nested too).
        const PhysicsState::GroundAsSaved saved(&f.physics, f.state.scene);
        GIANT_CHECK(f.state.scene.water.size() == 1 && f.state.scene.water[0] == lake);
        const PhysicsState::GroundAsSaved again(&f.physics, f.state.scene);
        GIANT_CHECK(f.state.scene.water.size() == 1);
    }
    GIANT_CHECK(f.state.scene.water.size() == 2 && f.state.scene.water[1] == pool);
    // One the author changed since is the scene's own: it stays when simulating stops.
    world::Water second = pool;
    second.name = "lake pool 2";
    f.physics.leave_water(f.state.scene, {second});
    GIANT_CHECK(f.state.scene.water.size() == 3);
    f.state.scene.water[2].level = 1.5f;
    f.physics.set_simulating(false);
    f.physics.restore_ground(f.state.scene);
    GIANT_CHECK(f.state.scene.water.size() == 2);
    GIANT_CHECK(f.state.scene.water[0] == lake && f.state.scene.water[1].name == "lake pool 2");
    GIANT_CHECK(f.physics.water_left().empty());
}

GIANT_TEST("physics: a water command and its undo while simulating never keep a lake the stirred water left, "
           "and it goes back where it was among the scene's water") {
    Fixture f;
    world::Water lake;
    lake.name = "lake";
    lake.level = 2.0f;
    lake.outline = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
    f.state.scene.water.push_back(lake);
    world::Water pool = lake;
    pool.name = "lake pool 1";
    pool.outline = {{12, 0}, {20, 0}, {20, 8}, {12, 8}};
    f.physics.set_simulating(true);
    f.physics.leave_water(f.state.scene, {pool});
    const auto names = [&] {
        std::string all;
        for (const world::Water& w : f.state.scene.water) all += w.name + ";";
        return all;
    };
    GIANT_CHECK(names() == "lake;lake pool 1;");
    // A pond made by command: the left lake is out of its snapshots, and back at its place after.
    const Json pond = {{"name", "pond"}, {"kind", "lake"}, {"level", 1.0},
                       {"outline", Json::array({Json::array({30, 0}), Json::array({40, 0}), Json::array({40, 10}),
                                                Json::array({30, 10})})}};
    GIANT_CHECK(f.run("create_water", pond).ok);
    GIANT_CHECK(names() == "lake;lake pool 1;pond;");
    // The left lake is not the author's to change by command while it is only left.
    GIANT_CHECK(!f.run("remove_water", {{"name", "lake pool 1"}}).ok);
    GIANT_CHECK(f.run("undo").ok && names() == "lake;lake pool 1;");
    GIANT_CHECK(f.run("redo").ok && names() == "lake;lake pool 1;pond;");
    GIANT_CHECK(f.physics.water_left().size() == 1);
    // Stopped: the left lake is gone, whatever was undone and redone meanwhile.
    f.physics.set_simulating(false);
    f.physics.restore_ground(f.state.scene);
    GIANT_CHECK(names() == "lake;pond;");
    GIANT_CHECK(f.run("undo").ok && names() == "lake;");
    GIANT_CHECK(f.run("redo").ok && names() == "lake;pond;");
    // Two left, with the scene's own between and after them: each back at its own place.
    f.physics.set_simulating(true);
    f.physics.leave_water(f.state.scene, {pool});
    world::Water second = pool;
    second.name = "lake pool 2";
    f.state.scene.water.insert(f.state.scene.water.begin(), second); // (as if left before the rest)
    f.physics.leave_water(f.state.scene, {});
    const std::string before = names();
    {
        const PhysicsState::GroundAsSaved saved(&f.physics, f.state.scene);
        GIANT_CHECK(names() == "lake pool 2;lake;pond;");
    }
    GIANT_CHECK(names() == before && before == "lake pool 2;lake;pond;lake pool 1;");
}


GIANT_TEST("physics: a cutscene's posed entities drive their bodies while simulating (pushing what is in the way), let go after") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {0, 0, 0}}, {"scale", {100, 1, 100}}});
    const world::EntityId door = f.create({{"shape", "cube"}, {"position", {0, 1, 0}}, {"scale", {0.5, 2, 4}}});
    const world::EntityId crate = f.create({{"shape", "cube"}, {"position", {3, 0.5, 0}}, {"body", "dynamic"}});
    const world::EntityId ghost = f.create({{"shape", "cube"}, {"position", {-5, 1, 0}}, {"body", "none"}});
    std::unordered_map<world::EntityId, world::Transform> posed;
    // Not simulating: nothing driven.
    posed[door] = f.state.scene.find(door)->transform;
    f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
    GIANT_CHECK(f.physics.driven() == 0);
    f.physics.set_simulating(true);
    f.physics.flush(f.state.scene);
    GIANT_CHECK(f.run("step_physics", {{"seconds", 0.5}}).ok);
    const double crate_was = f.at(crate).x;
    posed[ghost] = f.state.scene.find(ghost)->transform; // (no body: never driven)
    for (int i = 0; i < 120; ++i) {
        posed[door].position.x = 6.0 * (i + 1) / 120.0;
        f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
        if (i == 0) f.physics.flush(f.state.scene); // (its kinematic body made now, not over frames)
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
    }
    GIANT_CHECK(f.physics.driven() == 1);
    GIANT_CHECK(f.at(crate).x > crate_was + 2.0);
    // The cutscene over: let go, back where the scene has it.
    posed.clear();
    f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
    GIANT_CHECK(f.physics.driven() == 0);
    // Stopped simulating with one still posed: let go too.
    posed[door] = f.state.scene.find(door)->transform;
    f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
    GIANT_CHECK(f.physics.driven() == 1);
    f.physics.set_simulating(false);
    f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
    GIANT_CHECK(f.physics.driven() == 0);
}

GIANT_TEST("physics stress: a cutscene's most tracks (64) drive their bodies through a pile of crates, a lookup each a frame") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {0, 0, 0}}, {"scale", {400, 1, 400}}});
    std::unordered_map<world::EntityId, world::Transform> posed;
    for (int i = 0; i < 64; ++i) {
        const world::EntityId id = f.create({{"shape", "cube"}, {"position", {0, 1, i * 3.0}}, {"scale", {0.5, 2, 2}}});
        posed[id] = f.state.scene.find(id)->transform;
        for (int k = 0; k < 4; ++k) f.create({{"shape", "cube"}, {"position", {2.0 + k * 1.2, 0.5, i * 3.0}}, {"body", "dynamic"}});
    }
    f.physics.set_simulating(true);
    f.physics.flush(f.state.scene);
    f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
    f.physics.flush(f.state.scene);
    double most = 0.0, all = 0.0;
    for (int frame = 0; frame < 240; ++frame) {
        for (auto& [id, pose] : posed) pose.position.x = 10.0 * (frame + 1) / 240.0;
        const auto start = std::chrono::steady_clock::now();
        f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        most = std::max(most, ms);
        all += ms;
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
    }
    GIANT_CHECK(f.physics.driven() == 64);
    std::printf("[stress] drive 64 tracks: %.4f ms a frame on average, %.4f at most\n", all / 240.0, most);
    // Letting all 64 go at once queues them as edits (made again within the sync budget).
    const auto start = std::chrono::steady_clock::now();
    f.physics.drive_posed(f.state.scene, {}, 1.0 / 60.0);
    const double gone = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("[stress] let 64 go: %.3f ms\n", gone);
    GIANT_CHECK(f.physics.driven() == 0 && all / 240.0 < 1.0);
}

GIANT_TEST("physics: particles meet the physics world's bodies (a cast along a segment), characters' bodies left out") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {0, 0, 0}}, {"scale", {100, 1, 100}}});
    f.create({{"shape", "cube"}, {"position", {5, 1, 0}}, {"scale", {1, 2, 4}}});
    f.physics.flush(f.state.scene);
    const editor::PhysicsParticleWorld world(f.physics.world());
    render::ParticleHit hit;
    // Down onto the plane: a quarter of the way.
    GIANT_CHECK(world.cast({0.0, 1.0, 0.0}, {0.0, -3.0, 0.0}, hit));
    GIANT_CHECK(std::fabs(hit.fraction - 0.25) < 1e-3 && std::fabs(hit.point.y) < 1e-3 && hit.normal.y > 0.99f);
    // Along x into the cube's face at x 4.5.
    GIANT_CHECK(world.cast({0.0, 1.0, 0.0}, {9.0, 1.0, 0.0}, hit));
    GIANT_CHECK(std::fabs(hit.point.x - 4.5) < 1e-3 && hit.normal.x < -0.99f);
    // Nothing between, or no length: nothing met.
    GIANT_CHECK(!world.cast({0.0, 1.0, 0.0}, {2.0, 1.0, 0.0}, hit));
    GIANT_CHECK(!world.cast({0.0, 1.0, 0.0}, {0.0, 1.0, 0.0}, hit));
    // A character's body is passed through (sparks from a shot are born inside the one firing it).
    sim::CharacterDesc d;
    d.position = {2.0, 0.0, 0.0};
    const sim::CharacterId c = f.physics.world().add_character(d);
    GIANT_CHECK(c != sim::k_no_character);
    // (A plain ray meets it: it is there to be passed.)
    const std::optional<sim::RayHit> plain = f.physics.world().raycast({0.0, 1.0, 0.0}, {1.0f, 0.0f, 0.0f}, 9.0);
    GIANT_CHECK(plain.has_value() && plain->point.x < 4.0);
    GIANT_CHECK(world.cast({0.0, 1.0, 0.0}, {9.0, 1.0, 0.0}, hit) && std::fabs(hit.point.x - 4.5) < 1e-3);
    // From inside the cube outwards, nothing is met (a spark born in it flies out); from inside
    // towards a face it reaches from behind, that face is not met either.
    GIANT_CHECK(!world.cast({5.0, 1.0, 0.0}, {9.0, 1.0, 0.0}, hit));
    GIANT_CHECK(!world.cast({5.0, 1.0, 0.0}, {5.0, 1.0, 3.0}, hit));
}

GIANT_TEST("physics stress: 64 tracks growing every frame rescale their bodies, never compounded") {
    Fixture f;
    f.create({{"shape", "plane"}, {"position", {0, 0, 0}}, {"scale", {400, 1, 400}}});
    std::unordered_map<world::EntityId, world::Transform> posed;
    std::vector<world::EntityId> walls;
    for (int i = 0; i < 64; ++i) {
        const world::EntityId id = f.create({{"shape", "cube"}, {"position", {0, 1, i * 3.0}}, {"scale", {0.5, 2, 2}}});
        posed[id] = f.state.scene.find(id)->transform;
        walls.push_back(id);
        for (int k = 0; k < 4; ++k) f.create({{"shape", "cube"}, {"position", {2.0 + k * 1.2, 0.5, i * 3.0}}, {"body", "dynamic"}});
    }
    f.physics.set_simulating(true);
    f.physics.flush(f.state.scene);
    double most = 0.0, all = 0.0;
    for (int frame = 0; frame < 240; ++frame) {
        // Each grows 1x to 3x thick along x over the 4 s (a new scale every frame), and moves on.
        const float grown = 1.0f + 2.0f * static_cast<float>(frame + 1) / 240.0f;
        for (auto& [id, pose] : posed) {
            pose.position.x = 4.0 * (frame + 1) / 240.0;
            pose.scale = {0.5f * grown, 2.0f, 2.0f};
        }
        const auto start = std::chrono::steady_clock::now();
        f.physics.drive_posed(f.state.scene, posed, 1.0 / 60.0);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (frame > 0) { // (the first: their kinematic bodies queued, made where sent)
            most = std::max(most, ms);
            all += ms;
        }
        GIANT_CHECK(f.run("step_physics", {{"seconds", 1.0 / 60.0}}).ok);
    }
    std::printf("[stress] drive + rescale 64 tracks: %.4f ms a frame on average, %.4f at most\n", all / 239.0, most);
    // Each wall's far face where its pose puts it (x 4 + 0.75 = 4.75 m), not scaled again over its last scale.
    for (const world::EntityId id : {walls.front(), walls.back()}) {
        const DVec3 at = f.state.scene.find(id)->transform.position;
        const auto hit = f.physics.world().raycast({10.0, 1.0, at.z}, {-1.0f, 0.0f, 0.0f}, 20.0);
        GIANT_CHECK(hit && std::fabs(hit->point.x - 4.75) < 0.02);
    }
    // (A debug ASan build: a new shape and a wake query a body a frame. Under the thread sanitizer,
    // which times nothing as it runs elsewhere, only that it has not gone wild: 4.15 ms was seen.)
    double limit_ms = 4.0;
#if defined(__SANITIZE_THREAD__)
    limit_ms = 16.0;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
    limit_ms = 16.0;
#endif
#endif
    GIANT_CHECK(all / 239.0 < limit_ms);
}
