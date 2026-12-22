// Cutscenes in the editor (timeline piece 1): made, replaced and removed by
// command (undoable, saved with the scene), and played: the view driven and
// handed back, entities moved in the view only, clips and sounds fired once
// each as time passes them (a long step, a seek, a loop).
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/growth_state.h"
#include "../src/key_binds.h"
#include "../src/live_snapshot.h"
#include "../src/mesh_library.h"

#include "gltf_test_files.h"
#include "giant_test.h"

#include "giant/world/cutscene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

// The commands events run, stood in for: what each was given, in order.
struct Heard {
    std::vector<std::string> names;
    std::vector<Json> args;
};

struct Fixture {
    ai::CommandRegistry commands;
    MeshLibrary meshes{nullptr};
    EditorState state;
    CutsceneState cutscenes;
    Heard heard;
    Fixture() {
        state.meshes = &meshes;
        state.cutscenes = &cutscenes;
        register_scene_commands(commands, state);
        register_cutscene_commands(commands, state);
        for (const char* name : {"play_animation", "speak", "play_sound"}) {
            const bool added = commands.add({name, "stand-in", Json{{"type", "object"}}, false,
                                             [this, name](const Json& args, ai::CommandContext&) {
                                                 heard.names.emplace_back(name);
                                                 heard.args.push_back(args);
                                                 if (args.value("clip", std::string()) == "missing") {
                                                     return ai::CommandResult::failure("no clip called missing");
                                                 }
                                                 return ai::CommandResult::success(Json::object());
                                             }});
            GIANT_CHECK(added);
        }
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    world::EntityId entity(const DVec3& at) {
        const ai::CommandResult r = run("create_entity", {{"position", {at.x, at.y, at.z}}});
        GIANT_CHECK(r.ok);
        return r.value["id"].get<world::EntityId>();
    }
    // A frame as main has it: time on, the camera, the events run.
    void frame(double seconds) {
        cutscenes.update(state.scene, seconds);
        cutscenes.apply_camera(state.camera);
        (void)cutscenes.run_fired(commands);
    }
};

Json walk(world::EntityId id) {
    return {{"name", "walk"},
            {"seconds", 10},
            {"camera", {{{"t", 0}, {"position", {0, 2, 10}}, {"yaw", 359}, {"pitch", -5}, {"vertical_fov_degrees", 50}},
                        {{"t", 10}, {"position", {10, 2, 10}}, {"yaw", 1}, {"pitch", 5}, {"vertical_fov_degrees", 70},
                         {"ease", "smooth"}}}},
            {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", 10}, {"position", {10, 0, 0}}}}}}}},
            {"clips", {{{"t", 2}, {"entity", id}, {"clip", "wave"}, {"blend_seconds", 0.5}},
                       {{"t", 6}, {"entity", id}, {"clip", "sit"}}}},
            {"sounds", {{{"t", 4}, {"sound", "hello"}, {"entity", id}}, {{"t", 5}, {"sound", "boom"}, {"at", {1, 2, 3}}},
                        {{"t", 10}, {"sound", "end"}, {"at", {0, 0, 0}}}}}};
}

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

} // namespace

GIANT_TEST("cutscene commands: made, replaced, listed, removed; undone and redone; bad ones refused") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    ai::CommandResult r = f.run("set_cutscene", walk(id));
    GIANT_CHECK(r.ok && r.value["created"] == true && r.value["camera_keys"] == 2 && r.value["clips"] == 2 && r.value["sounds"] == 3);
    GIANT_CHECK(f.state.scene.cutscenes.size() == 1 && f.state.scene.cutscenes[0].tracks[0].entity == id);
    // Replaced whole by name.
    Json shorter = walk(id);
    shorter["seconds"] = 20;
    shorter.erase("clips");
    r = f.run("set_cutscene", shorter);
    GIANT_CHECK(r.ok && r.value["created"] == false && f.state.scene.cutscenes[0].seconds == 20.0 &&
                f.state.scene.cutscenes[0].clips.empty());
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0].clips.size() == 2);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.cutscenes[0].clips.empty());
    GIANT_CHECK(f.run("undo").ok);

    // Listed, and one in full as set_cutscene takes it.
    r = f.run("get_cutscenes");
    GIANT_CHECK(r.ok && r.value["cutscenes"].size() == 1 && r.value["cutscenes"][0]["name"] == "walk");
    r = f.run("get_cutscenes", {{"name", "walk"}});
    GIANT_CHECK(r.ok && r.value["cutscene"]["camera"].size() == 2 && r.value["cutscene"]["camera"][1]["ease"] == "smooth" &&
                r.value["cutscene"]["camera"][0]["yaw"] == 359.0 && r.value["missing"] == Json::array());
    GIANT_CHECK(!f.run("get_cutscenes", {{"name", "nope"}}).ok);
    // What get_cutscenes gives back makes the same again.
    Json again = r.value["cutscene"];
    again["name"] = "walk_2";
    GIANT_CHECK(f.run("set_cutscene", again).ok);
    GIANT_CHECK(f.state.scene.cutscenes[1].tracks == f.state.scene.cutscenes[0].tracks &&
                f.state.scene.cutscenes[1].sounds == f.state.scene.cutscenes[0].sounds);

    // Refused, the scene left as it was: an entity not in the scene, keys out of order, the schema's limits.
    Json bad = walk(id + 100);
    r = f.run("set_cutscene", bad);
    GIANT_CHECK(!r.ok && r.error.find("not in the scene") != std::string::npos);
    bad = walk(id);
    bad["camera"][1]["t"] = 0;
    r = f.run("set_cutscene", bad);
    GIANT_CHECK(!r.ok && r.error.find("camera[1].t must be later") != std::string::npos);
    bad = walk(id);
    bad["seconds"] = 5; // keys past its end
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
    bad = walk(id);
    bad["sounds"][0].erase("entity");
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
    bad = walk(id);
    bad["camera"][0]["yaw"] = std::nan("");
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
    bad = walk(id);
    bad["camera"][0]["vertical_fov_degrees"] = 5; // (set_camera's range: 10 to 120)
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
    bad = walk(id);
    bad["camera"][0]["yaw_degrees"] = 3; // (set_camera's names)
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
    GIANT_CHECK(!f.run("set_cutscene", {{"name", "short"}, {"seconds", 0.005}}).ok); // (0.01 at least)
    GIANT_CHECK(f.run("set_cutscene", {{"name", "short"}, {"seconds", 0.01}}).ok && f.run("remove_cutscene", {{"name", "short"}}).ok);
    GIANT_CHECK(f.state.scene.cutscenes.size() == 2 && f.state.scene.cutscenes[0].seconds == 10.0);

    // Saved with the scene.
    world::Scene loaded;
    GIANT_CHECK(!world::load_scene(world::save_scene(f.state.scene), loaded));
    GIANT_CHECK(loaded.cutscenes == f.state.scene.cutscenes);

    // Removed; undone; redone.
    GIANT_CHECK(f.run("remove_cutscene", {{"name", "walk"}}).ok && f.state.scene.cutscenes.size() == 1);
    GIANT_CHECK(!f.run("remove_cutscene", {{"name", "walk"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes.size() == 2 && f.state.scene.cutscenes[0].name == "walk");
    GIANT_CHECK(f.run("redo").ok && f.state.scene.cutscenes.size() == 1 && f.state.scene.cutscenes[0].name == "walk_2");

    // At most 64.
    GIANT_CHECK(f.run("remove_cutscene", {{"name", "walk_2"}}).ok);
    for (int i = 0; i < 64; ++i) {
        Json c = {{"name", "c" + std::to_string(i)}, {"seconds", 1}};
        GIANT_CHECK(f.run("set_cutscene", c).ok);
    }
    r = f.run("set_cutscene", {{"name", "one_more"}, {"seconds", 1}});
    GIANT_CHECK(!r.ok && r.error.find("at most 64") != std::string::npos);
    GIANT_CHECK(f.run("set_cutscene", {{"name", "c3"}, {"seconds", 2}}).ok); // (replacing is fine)
}

GIANT_TEST("cutscene playing: the view driven through its keys and handed back; entities moved in the view only") {
    Fixture f;
    const world::EntityId id = f.entity({5, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    f.state.camera.position = {100, 50, 100};
    f.state.camera.yaw_degrees = 33.0f;
    f.state.camera.vertical_fov_degrees = 60.0f;
    ai::CommandResult r = f.run("play_cutscene", {{"name", "walk"}});
    GIANT_CHECK(r.ok && r.value["playing"] == true && r.value["drives_camera"] == true && r.value["entities"] == Json::array({id}));
    // Its first key at once.
    GIANT_CHECK(near(f.state.camera.position.x, 0) && near(f.state.camera.yaw_degrees, -1, 1e-4) &&
                near(f.state.camera.vertical_fov_degrees, 50, 1e-4));
    f.frame(5.0);
    // Half way: 359 to 1 the short way (through 0), smooth (smoothstep 0.5 is 0.5).
    GIANT_CHECK(near(f.state.camera.position.x, 5, 1e-6) && near(f.state.camera.yaw_degrees, 0, 1e-3) &&
                near(f.state.camera.pitch_degrees, 0, 1e-4) && near(f.state.camera.vertical_fov_degrees, 60, 1e-3));
    // The entity is drawn along its track; the scene keeps where it stands.
    GIANT_CHECK(f.cutscenes.poses().contains(id) && near(f.cutscenes.poses().at(id).position.x, 5, 1e-6));
    GIANT_CHECK(f.state.scene.find(id)->transform.position == DVec3(5, 0, 5));
    GIANT_CHECK(!f.cutscenes.moved().empty() || !f.cutscenes.redraw().empty());
    f.cutscenes.clear_moved();
    GIANT_CHECK(f.commands.undo_names().size() == 2); // (made and set: nothing of playing on the history)
    // Stopped by command: handed back, the entity let go (its cell drawn again).
    r = f.run("stop_cutscene");
    GIANT_CHECK(r.ok && r.value["stopped"] == "walk");
    GIANT_CHECK(f.state.camera.position == DVec3(100, 50, 100) && f.state.camera.yaw_degrees == 33.0f &&
                f.state.camera.vertical_fov_degrees == 60.0f);
    GIANT_CHECK(f.cutscenes.poses().empty() && f.cutscenes.redraw().size() == 1 && f.cutscenes.redraw()[0] == id);
    GIANT_CHECK(f.run("stop_cutscene").value["stopped"].is_null());

    // Played to its end (stop): handed back by itself.
    f.cutscenes.clear_moved();
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 8}}).ok);
    f.frame(1.0);
    GIANT_CHECK(f.cutscenes.playing() && near(f.state.camera.position.x, 9, 0.1));
    f.frame(1.5);
    GIANT_CHECK(!f.cutscenes.playing() && f.state.camera.position == DVec3(100, 50, 100) && f.cutscenes.poses().empty());

    // Set by someone else meanwhile (play's eyes, set_camera): theirs stays when it ends.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(0.5);
    f.state.camera.position = {7, 7, 7};
    f.frame(0.5); // (driven again over it)
    GIANT_CHECK(!(f.state.camera.position == DVec3(7, 7, 7)));
    GIANT_CHECK(f.run("stop_cutscene").ok && f.state.camera.position == DVec3(7, 7, 7));

    // Hold: its last moment until stopped.
    Json held = walk(id);
    held["end"] = "hold";
    GIANT_CHECK(f.run("set_cutscene", held).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"speed", 2}}).ok);
    f.frame(6.0); // 12 seconds in, at speed 2
    GIANT_CHECK(f.cutscenes.playing() && f.cutscenes.held() && f.cutscenes.time() == 10.0 &&
                near(f.state.camera.position.x, 10) && near(f.cutscenes.poses().at(id).position.x, 10));
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.ok && r.value["held"] == true && r.value["time"] == 10.0 && r.value["speed"] == 2.0);

    // A deleted entity's track is skipped (counted), the rest plays.
    GIANT_CHECK(f.run("delete_entities", {{"ids", {id}}}).ok);
    f.frame(0.1);
    GIANT_CHECK(f.cutscenes.missing() == 1 && f.cutscenes.poses().empty() && f.cutscenes.drives_camera());
    GIANT_CHECK(f.run("get_cutscenes").value["cutscenes"][0]["missing"] == Json::array({id}));
    // Another scene: it stops.
    GIANT_CHECK(f.run("new_scene").ok);
    f.frame(0.1);
    GIANT_CHECK(!f.cutscenes.playing());
}

GIANT_TEST("cutscene focus: a shot's depth of field follows its keys in the frame's settings; the view's own untouched; keys keep it") {
    Fixture f;
    Json shot = {{"name", "pull"},
                 {"seconds", 4},
                 {"camera", {{{"t", 0}, {"position", {0, 2, 0}}, {"focus", 1}, {"focus_blur", 0.2}},
                             {{"t", 4}, {"position", {0, 2, 4}}, {"focus", 100}, {"focus_blur", 1}}}}};
    ai::CommandResult r = f.run("set_cutscene", shot);
    GIANT_CHECK(r.ok);
    r = f.run("get_cutscenes", {{"name", "pull"}});
    GIANT_CHECK(r.ok && r.value.dump().find("\"focus_blur\"") != std::string::npos);
    // Not playing: nothing laid.
    render::RenderSettings frame = f.state.render_settings;
    if (f.cutscenes.drives_camera()) lay_shot_focus(frame, f.cutscenes.camera_pose());
    GIANT_CHECK(!frame.depth_of_field);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "pull"}}).ok && f.cutscenes.drives_camera());
    f.frame(2.0);
    lay_shot_focus(frame, f.cutscenes.camera_pose());
    GIANT_CHECK(frame.depth_of_field && near(frame.dof_focus, 10, 1e-3) && near(frame.dof_blur, 0.6, 1e-5) &&
                near(frame.dof_range, 1.5, 1e-3) && near(frame.dof_falloff, 15, 1e-2));
    // Focused 100 m off: the blur a fifth of the key's (a far focus is sharp nearly everywhere).
    world::CameraPose far_pose;
    far_pose.focus = 100.0f;
    far_pose.focus_blur = 1.0f;
    render::RenderSettings far_frame;
    lay_shot_focus(far_frame, far_pose);
    GIANT_CHECK(far_frame.depth_of_field && far_frame.dof_focus == 100.0f && near(far_frame.dof_blur, 0.2, 1e-5));
    const render::FocusLook look = render::focus_look(frame);
    GIANT_CHECK(look.on && render::focus_blur(look, 10.0f) == 0.0f && render::focus_blur(look, 1000.0f) > 0.9f);
    GIANT_CHECK(!f.state.render_settings.depth_of_field); // (the view's own settings as they were)
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.ok && near(r.value["camera"]["focus"].get<double>(), 10, 1e-3) && near(r.value["camera"]["focus_blur"].get<double>(), 0.6, 1e-5));
    GIANT_CHECK(f.run("stop_cutscene").ok && !f.cutscenes.drives_camera());
    // A key put between takes the focus the shot has there; one replaced keeps its own unless given.
    r = f.run("set_cutscene_key", {{"name", "pull"}, {"t", 2}});
    const std::vector<world::CameraKey>& keys = f.state.scene.cutscenes[0].camera;
    GIANT_CHECK(r.ok && keys.size() == 3 && near(keys[1].focus, 10, 1e-3) && near(keys[1].focus_blur, 0.6, 1e-5));
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "pull"}, {"t", 2}, {"focus", 3}}).ok && keys[1].focus == 3.0f &&
                near(keys[1].focus_blur, 0.6, 1e-5));
    GIANT_CHECK(f.run("key_camera_here", {{"name", "pull"}, {"t", 3}}).ok && keys.size() == 4 && keys[2].focus > 3.0f && keys[2].focus < 100.0f);
    // Refused: out of range, on a track's key, or on a cutscene whose keys have none.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "pull"}, {"t", 2}, {"focus", 0.01}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "pull"}, {"t", 2}, {"focus_blur", 2}}).ok);
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "pull"}, {"t", 1}, {"entity", id}, {"position", {0, 0, 0}}, {"focus", 2}}).ok);
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    // A cutscene whose keys had no focus: one key given it gives it to them all; undone in one; null takes it off all.
    const auto keys_of = [&](const char* name) -> const std::vector<world::CameraKey>& {
        for (const world::Cutscene& c : f.state.scene.cutscenes) {
            if (c.name == name) return c.camera;
        }
        GIANT_CHECK(false);
        return f.state.scene.cutscenes[0].camera;
    };
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"focus_blur", 0.9}}).ok && keys_of("walk")[0].focus_blur == 0.5f);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 5}, {"focus", 2}, {"focus_blur", 0.8}}).ok && keys_of("walk").size() == 3);
    for (const world::CameraKey& k : keys_of("walk")) GIANT_CHECK(k.focus == 2.0f && k.focus_blur == 0.8f);
    GIANT_CHECK(f.run("undo").ok && keys_of("walk").size() == 2 && keys_of("walk")[0].focus == 0.0f);
    GIANT_CHECK(f.run("redo").ok && keys_of("walk")[2].focus == 2.0f);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 5}, {"focus", nullptr}, {"focus_blur", 0.3}}).ok);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 5}, {"focus", nullptr}}).ok);
    for (const world::CameraKey& k : keys_of("walk")) GIANT_CHECK(k.focus == 0.0f && k.focus_blur == 0.5f);
    // A first key made with a focus.
    GIANT_CHECK(f.run("set_cutscene", {{"name", "one"}, {"seconds", 2}}).ok);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "one"}, {"t", 0}, {"position", {0, 0, 0}}, {"focus", 4}}).ok &&
                keys_of("one")[0].focus == 4.0f);
    // A pose without focus, or a bad one, leaves a frame's settings alone.
    render::RenderSettings plain;
    lay_shot_focus(plain, world::CameraPose{});
    world::CameraPose bad;
    bad.focus = std::nanf("");
    lay_shot_focus(plain, bad);
    bad.focus = std::numeric_limits<float>::infinity();
    lay_shot_focus(plain, bad);
    bad.focus = 5.0f;
    bad.focus_blur = std::nanf("");
    lay_shot_focus(plain, bad);
    GIANT_CHECK(!plain.depth_of_field && plain.dof_focus == render::RenderSettings{}.dof_focus);
}

GIANT_TEST("cutscene playing: events fire once each, across a long step, after a seek, round a loop") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    // Small steps: each fires as time passes it, as its command.
    for (int i = 0; i < 45; ++i) f.frame(0.1);
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_animation", "speak"}));
    GIANT_CHECK(f.heard.args[0]["id"] == id && f.heard.args[0]["clip"] == "wave" && f.heard.args[0]["blend_seconds"] == 0.5 &&
                f.heard.args[0]["loop"] == true && f.heard.args[0]["speed"] == 1.0); // (play_animation's defaults)
    GIANT_CHECK(!f.heard.args[1].contains("rate")); // (none given: the command's own)
    GIANT_CHECK(f.heard.args[1]["id"] == id && f.heard.args[1]["sound"] == "hello");
    // One long step over the rest: each once, in time order; the one at its very end too.
    f.frame(100.0);
    GIANT_CHECK(f.heard.names ==
                std::vector<std::string>({"play_animation", "speak", "play_sound", "play_animation", "play_sound"}));
    GIANT_CHECK(f.heard.args[2]["at"] == Json::array({1.0, 2.0, 3.0}) && f.heard.args[3]["clip"] == "sit" &&
                f.heard.args[4]["sound"] == "end");
    GIANT_CHECK(!f.cutscenes.playing() && f.cutscenes.clips_fired() == 2 && f.cutscenes.sounds_fired() == 3);
    f.frame(1.0);
    GIANT_CHECK(f.heard.names.size() == 5);

    // From 4.5: what lies before does not fire; a seek back and forth fires nothing it jumps over.
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 4.5}}).ok);
    f.frame(1.0); // 5.5: boom
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_sound"}));
    f.cutscenes.seek(1.0);
    f.frame(1.5); // 2.5: wave
    f.cutscenes.seek(9.0);
    f.frame(0.5); // 9.5: nothing
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_sound", "play_animation"}));
    // An event at the time played from fires.
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 2}}).ok);
    f.frame(0.01);
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_animation"}));
    // Speed 0 holds it: nothing fires.
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 4}, {"speed", 0}}).ok);
    for (int i = 0; i < 10; ++i) f.frame(1.0);
    GIANT_CHECK(f.heard.names.empty() && f.cutscenes.time() == 4.0);

    // A loop: round again, each event once a pass; a step over whole passes fires each once at most.
    Json loop = walk(id);
    loop["end"] = "loop";
    GIANT_CHECK(f.run("set_cutscene", loop).ok);
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    for (int i = 0; i < 25; ++i) f.frame(1.0); // two passes and a half
    GIANT_CHECK(f.cutscenes.playing() && f.cutscenes.passes() == 2 && near(f.cutscenes.time(), 5.0));
    GIANT_CHECK(f.cutscenes.clips_fired() == 5 && f.cutscenes.sounds_fired() == 7); // (2 + 2 + 1 clips, 3 + 3 + 1 sounds)
    f.heard = {};
    f.frame(1000.0); // from 5: the rest of this pass, whole passes skipped, then up to 5 again
    GIANT_CHECK(f.cutscenes.passes() == 102 && near(f.cutscenes.time(), 5.0, 1e-6));
    GIANT_CHECK(f.heard.names.size() == 5); // (boom, sit, end; wave, hello: each once)
    // A step ending past where it started fires nothing twice: from 3, 12 seconds on ends at 5
    // (the new pass only up to 3: hello at 4 fired in the pass before, in this step).
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 3}}).ok);
    f.heard = {};
    f.frame(12.0);
    GIANT_CHECK(near(f.cutscenes.time(), 5.0, 1e-9) && f.heard.names.size() == 5);
    int hellos = 0;
    for (const Json& a : f.heard.args) hellos += a.value("sound", std::string()) == "hello" ? 1 : 0;
    GIANT_CHECK(hellos == 1);
    f.heard = {};
    f.frame(0.5); // (boom at 5: once, now)
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_sound"}));

    // step_cutscene moves by exactly its seconds; events wait for the frame to run them.
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"speed", 3}}).ok);
    ai::CommandResult r = f.run("step_cutscene", {{"seconds", 2.5}});
    GIANT_CHECK(r.ok && r.value["time"] == 2.5 && r.value["queued"] == 1 && near(f.state.camera.position.x, 2.5, 0.5));
    GIANT_CHECK(f.heard.names.empty());
    GIANT_CHECK(f.cutscenes.run_fired(f.commands) == 1 && f.heard.names.size() == 1);
    // A command that fails is counted and said, the rest still run.
    Json failing = walk(id);
    failing["clips"][0]["clip"] = "missing";
    GIANT_CHECK(f.run("set_cutscene", failing).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(4.5);
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.value["failed"] == 1 && r.value["last_error"].get<std::string>().find("no clip called missing") != std::string::npos &&
                r.value["sounds_fired"] == 1);
}

GIANT_TEST("cutscene playing: an edit to the one playing is taken up at its time; removing it stops it") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0});
    const world::EntityId b = f.entity({0, 0, 0});
    Json c = walk(a);
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(3.0);
    GIANT_CHECK(f.cutscenes.poses().contains(a));
    // Its track moved to b: a let go, b moved; time kept; events passed not fired again.
    c["tracks"][0]["entity"] = b;
    const usize heard = f.heard.names.size();
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    GIANT_CHECK(f.cutscenes.time() == 3.0 && !f.cutscenes.poses().contains(a));
    f.frame(0.5);
    GIANT_CHECK(f.cutscenes.poses().contains(b) && f.heard.names.size() == heard);
    // Removed: stopped, handed back.
    GIANT_CHECK(f.run("remove_cutscene", {{"name", "walk"}}).ok && !f.cutscenes.playing() && f.cutscenes.poses().empty());
    GIANT_CHECK(!f.run("play_cutscene", {{"name", "walk"}}).ok);
    GIANT_CHECK(f.run("undo").ok && f.run("play_cutscene", {{"name", "walk"}, {"from", 3}}).ok);
    GIANT_CHECK(!f.run("play_cutscene", {{"name", "walk"}, {"from", 11}}).ok);
    // A cutscene with no camera keys leaves the view alone.
    GIANT_CHECK(f.run("stop_cutscene").ok);
    f.state.camera.position = {1, 2, 3};
    GIANT_CHECK(f.run("set_cutscene", {{"name", "quiet"}, {"seconds", 1}, {"sounds", {{{"t", 0.5}, {"sound", "s"}, {"at", {0, 0, 0}}}}}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "quiet"}}).ok);
    f.frame(0.6);
    GIANT_CHECK(f.state.camera.position == DVec3(1, 2, 3) && !f.cutscenes.drives_camera());
}

// The largest cutscene (every cap) played at tiny and huge steps: correct, finite, its queue within its cap.
// (A cheap regression of the stress test; set_cutscene's own refusals are checked above.)
GIANT_TEST("cutscene stress: the largest cutscene played at tiny and huge steps stays correct") {
    Fixture f;
    std::vector<world::EntityId> ids;
    for (usize i = 0; i < world::k_max_cutscene_tracks; ++i) ids.push_back(f.entity({static_cast<double>(i), 0, 0}));
    world::Cutscene big;
    big.name = "big";
    big.seconds = world::k_max_cutscene_seconds;
    big.end = world::CutsceneEnd::loop;
    for (usize k = 0; k < world::k_max_cutscene_keys; ++k) {
        const double t = big.seconds * static_cast<double>(k) / static_cast<double>(world::k_max_cutscene_keys);
        big.camera.push_back({t, {std::sin(t) * 100.0, 10.0 + t, std::cos(t) * 100.0}, static_cast<float>(std::fmod(t * 37.0, 720.0) - 360.0),
                              static_cast<float>(std::fmod(t, 80.0) - 40.0), 30.0f + static_cast<float>(std::fmod(t, 60.0)),
                              k % 2 == 0 ? world::CutsceneEase::smooth : world::CutsceneEase::linear});
    }
    const usize per_track = world::k_max_cutscene_track_keys / world::k_max_cutscene_tracks;
    for (const world::EntityId id : ids) {
        world::EntityTrack track;
        track.entity = id;
        track.turns = track.scales = true;
        for (usize k = 0; k < per_track; ++k) {
            const double t = big.seconds * static_cast<double>(k) / static_cast<double>(per_track);
            track.keys.push_back({t, {t, std::sin(t), static_cast<double>(id)}, quat_from_euler({0, static_cast<float>(k * 13 % 360), 0}),
                                  {1.0f, 1.0f + static_cast<float>(k % 3), 1.0f}, world::CutsceneEase::smooth});
        }
        big.tracks.push_back(std::move(track));
    }
    for (usize i = 0; i < world::k_max_cutscene_events; ++i) {
        const double t = big.seconds * static_cast<double>(i) / static_cast<double>(world::k_max_cutscene_events);
        big.clips.push_back({t, ids[i % ids.size()], "c", 0.2f, false});
        big.sounds.push_back({t, "s", 0, {1, 2, 3}, 1.0f});
    }
    GIANT_CHECK(!world::check_cutscene(big) && !world::check_cutscene_totals(std::span(&big, 1)));
    f.state.scene.cutscenes.push_back(big);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "big"}}).ok);
    // Tiny steps: posed every frame, the camera finite, events a few at a time.
    for (int i = 0; i < 2000; ++i) {
        f.frame(1.0 / 240.0);
        f.cutscenes.clear_moved();
    }
    GIANT_CHECK(f.cutscenes.posed() == world::k_max_cutscene_tracks && f.cutscenes.missing() == 0 &&
                near(f.cutscenes.time(), 2000.0 / 240.0, 1e-6));
    GIANT_CHECK(f.cutscenes.clips_fired() == f.cutscenes.sounds_fired() && f.cutscenes.clips_fired() == 15); // (t < 8.33: 0 to 14)
    // Huge steps round the loop: each event once a step at most (2048), none dropped; run
    // k_events_per_frame a frame until the queue is empty.
    for (int i = 0; i < 4; ++i) {
        f.cutscenes.update(f.state.scene, 977.0);
        GIANT_CHECK(f.cutscenes.fired().size() <= 2 * world::k_max_cutscene_events);
        f.cutscenes.apply_camera(f.state.camera);
        f.heard = {};
        while (!f.cutscenes.fired().empty()) GIANT_CHECK(f.cutscenes.run_fired(f.commands) <= CutsceneState::k_events_per_frame);
        f.cutscenes.clear_moved();
    }
    GIANT_CHECK(f.cutscenes.dropped() == 0 && f.cutscenes.playing() && std::isfinite(f.state.camera.position.x) &&
                std::isfinite(f.state.camera.yaw_degrees) && f.state.camera.pitch_degrees >= -89.0f &&
                f.state.camera.pitch_degrees <= 89.0f);
    for (const auto& [id, t] : f.cutscenes.poses()) {
        GIANT_CHECK(std::isfinite(t.position.x) && std::isfinite(t.rotation.w) && std::isfinite(t.scale.y));
    }
}

// (The real-GPU stress test: a 0.01 s loop at speed 16 cost ~15 ms of CPU a frame against 1.4 ms,
// growing with the passes a frame. Each frame put the view and the entity at the point of the loop
// the frame's length picked: a camera thrown about its whole path every frame, the voxel world
// shifting after it, the entity's cell redrawn.)
GIANT_TEST("cutscene loop shorter than a frame: a frame's work is a normal cutscene's, however many passes") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    const auto loop_of = [&](const char* name, double seconds) {
        return Json{{"name", name},
                    {"seconds", seconds},
                    {"end", "loop"},
                    {"camera", {{{"t", 0}, {"position", {0, 2, 10}}}, {{"t", seconds}, {"position", {100, 2, 10}}}}},
                    {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", seconds}, {"position", {5, 0, 0}}}}}}}}};
    };
    GIANT_CHECK(f.run("set_cutscene", loop_of("blink", 0.01)).ok);
    GIANT_CHECK(f.run("set_cutscene", loop_of("slow", 10.0)).ok);
    // The work a frame leaves for the rest of it: entities noted to draw elsewhere, and how far the view moved.
    struct Work {
        usize notes = 0;     // moved() and redraw() entries, all frames
        double travel = 0.0; // metres the camera moved, all frames
        double jump = 0.0;   // the most it moved in one frame
    };
    // Frames of frame_length(i) seconds on the one playing.
    const auto drive = [&](auto frame_length, int frames) {
        Work w;
        DVec3 at = f.state.camera.position;
        for (int i = 0; i < frames; ++i) {
            f.frame(frame_length(i));
            w.notes += f.cutscenes.moved().size() + f.cutscenes.redraw().size() + (f.cutscenes.redraw_all() ? usize{1000} : usize{0});
            f.cutscenes.clear_moved();
            const double moved = length(f.state.camera.position - at);
            w.travel += moved;
            w.jump = std::max(w.jump, moved);
            at = f.state.camera.position;
        }
        return w;
    };
    const auto run = [&](const char* name, float speed, int frames) {
        GIANT_CHECK(f.run("play_cutscene", {{"name", name}, {"speed", speed}}).ok);
        f.frame(0.0);
        f.cutscenes.clear_moved();
        // (A real frame's length wavers.)
        return drive([](int i) { return 1.0 / 60.0 + static_cast<double>(i % 7) * 1e-4; }, frames);
    };
    const int frames = 240;
    const Work normal = run("slow", 1.0f, frames); // 100 m in 10 s: 0.17 m a frame, its entity noted each frame
    GIANT_CHECK(normal.notes == static_cast<usize>(frames) && normal.jump < 0.2 && normal.travel > 30.0);
    for (const float speed : {1.0f, 4.0f, 16.0f}) {
        const Work w = run("blink", speed, frames);
        // Round the loop 1.7 to 27 times a frame: time and passes go on, the view and the entity stay.
        GIANT_CHECK(f.cutscenes.passes() >= static_cast<u32>(static_cast<float>(frames) * speed));
        GIANT_CHECK(f.cutscenes.time() >= 0.0 && f.cutscenes.time() < 0.01 && f.cutscenes.shown_time() == 0.0);
        GIANT_CHECK(w.notes <= normal.notes && w.jump <= normal.jump && w.travel <= normal.travel);
        GIANT_CHECK(w.notes == 0 && w.travel == 0.0);
    }
    const Json state = f.run("get_cutscene_state").value;
    GIANT_CHECK(state["shown_time"] == 0.0 && state["passes"].get<u32>() > 0);
    // Steps shorter than the loop move it as any cutscene: 0.0017 s of 0.01 a frame.
    const Work slowed = run("blink", 0.1f, frames);
    GIANT_CHECK(slowed.notes > 0 && slowed.travel > 0.0 && f.cutscenes.shown_time() == f.cutscenes.time());
    // A fixed step (frames exported one by one, step_cutscene) shows exactly its time, also round it whole.
    const double shown = f.cutscenes.shown_time();
    f.cutscenes.advance(f.state.scene, 0.025);
    GIANT_CHECK(f.cutscenes.shown_time() == f.cutscenes.time() && near(f.cutscenes.time(), std::fmod(shown + 0.025, 0.01), 1e-9));
    for (const float speed : {0.1f, 16.0f}) { // (frames moving it, and frames keeping it still)
        (void)run("blink", speed, 10);
        const Json stepped = f.run("step_cutscene", {{"seconds", 0.025}}).value;
        GIANT_CHECK(stepped["shown_time"] == stepped["time"] && f.cutscenes.shown_time() == f.cutscenes.time());
        const double cx = f.cutscenes.shown_time() / 0.01 * 100.0; // (the camera where that time puts it)
        f.cutscenes.apply_camera(f.state.camera);
        GIANT_CHECK(near(f.state.camera.position.x, cx, 1e-6));
    }

    // Frames stepping half the loop to just under all of it: still (no strobe a frame between them).
    for (const float speed : {0.31f, 0.5f, 0.59f}) { // (0.52 to 0.98 of the loop a frame, and more as frames waver)
        const Work w = run("blink", speed, frames);
        GIANT_CHECK(w.notes == 0 && w.travel == 0.0 && w.jump == 0.0);
        GIANT_CHECK(f.cutscenes.shown_time() == 0.0 && f.cutscenes.passes() > 0);
    }
    // Frames wavering about half the loop (0.46 and 0.54 of it): once one steps half, still from then on.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "blink"}}).ok);
    f.frame(0.0);
    f.cutscenes.clear_moved();
    const Work wavering = drive([](int i) { return i % 2 == 0 ? 0.0046 : 0.0054; }, frames);
    GIANT_CHECK(wavering.jump < 64.0 && wavering.travel < 64.0 && wavering.notes <= 1); // (its first frame only)
    // Down to 0.42 and 0.48 of it: still (not let go above 0.4); under 0.4 it moves again, showing its time.
    const Work above = drive([](int i) { return i % 2 == 0 ? 0.0042 : 0.0048; }, frames);
    GIANT_CHECK(above.notes == 0 && above.travel == 0.0 && f.cutscenes.shown_time() != f.cutscenes.time());
    const Work below = drive([](int) { return 0.0035; }, frames);
    GIANT_CHECK(below.notes > 0 && below.travel > 0.0 && f.cutscenes.shown_time() == f.cutscenes.time());

    // Timed (printed, not checked: a sanitized debug build): a frame of each, CutsceneState's share.
    const auto time_frames = [&](const char* name, float speed) {
        GIANT_CHECK(f.run("play_cutscene", {{"name", name}, {"speed", speed}}).ok);
        const auto start = std::chrono::steady_clock::now();
        const int n = 20000;
        for (int i = 0; i < n; ++i) {
            f.frame(1.0 / 60.0);
            f.cutscenes.clear_moved();
        }
        return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / n;
    };
    const double us_normal = time_frames("slow", 1.0f);
    const double us_blink = time_frames("blink", 16.0f);
    std::printf("cutscene frame: 10 s at speed 1 %.2f us, 0.01 s loop at speed 16 %.2f us (%u passes)\n", us_normal,
                us_blink, f.cutscenes.passes());
}

namespace {

// A cutscene of `n` tracks, one for each of `ids`, moving them along x over 10 seconds.
Json many_tracks(const char* name, const std::vector<world::EntityId>& ids) {
    Json tracks = Json::array();
    for (const world::EntityId id : ids) {
        tracks.push_back({{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}}, {{"t", 10}, {"position", {10, 0, 0}}}}}});
    }
    return {{"name", name}, {"seconds", 10}, {"tracks", std::move(tracks)}};
}

bool has(std::span<const world::EntityId> list, world::EntityId id) { return std::find(list.begin(), list.end(), id) != list.end(); }

} // namespace

GIANT_TEST("cutscene playing: two of 64 tracks played and stopped in one frame: every entity drawn again, each once") {
    Fixture f;
    std::vector<world::EntityId> a, b, c;
    for (usize i = 0; i < world::k_max_cutscene_tracks; ++i) {
        a.push_back(f.entity({static_cast<double>(i), 0, 0}));
        b.push_back(f.entity({static_cast<double>(i), 0, 5}));
        c.push_back(f.entity({static_cast<double>(i), 0, 9}));
    }
    GIANT_CHECK(f.run("set_cutscene", many_tracks("a", a)).ok && f.run("set_cutscene", many_tracks("b", b)).ok &&
                f.run("set_cutscene", many_tracks("c", c)).ok);
    f.cutscenes.clear_moved();
    // One frame: a played, b played (a let go), a played again (b let go, a posed again), then stopped.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "a"}}).ok);
    f.cutscenes.update(f.state.scene, 1.0); // (a's entities moved too)
    GIANT_CHECK(f.run("play_cutscene", {{"name", "b"}}).ok && f.run("play_cutscene", {{"name", "a"}}).ok);
    GIANT_CHECK(f.run("stop_cutscene").ok && f.cutscenes.poses().empty());
    GIANT_CHECK(f.cutscenes.redraw().size() == 2 * world::k_max_cutscene_tracks && !f.cutscenes.redraw_all());
    for (const world::EntityId id : a) GIANT_CHECK(has(f.cutscenes.redraw(), id));
    for (const world::EntityId id : b) GIANT_CHECK(has(f.cutscenes.redraw(), id));
    // Each once.
    std::vector<world::EntityId> sorted(f.cutscenes.redraw().begin(), f.cutscenes.redraw().end());
    std::sort(sorted.begin(), sorted.end());
    GIANT_CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
    // A third in the same frame: past what is noted, every cell is drawn again (none left where it was).
    GIANT_CHECK(f.run("play_cutscene", {{"name", "c"}}).ok && f.cutscenes.redraw_all());
    f.cutscenes.clear_moved();
    GIANT_CHECK(!f.cutscenes.redraw_all() && f.cutscenes.redraw().empty());
}

GIANT_TEST("cutscene playing: another scene stops it before it is drawn; stopping or replacing it drops its events, an end keeps them") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    // Events passed by a step wait for the frame; another scene comes first: followed before drawing, dropped.
    GIANT_CHECK(f.run("step_cutscene", {{"seconds", 4.5}}).ok && f.cutscenes.fired().size() == 2);
    GIANT_CHECK(f.run("new_scene").ok);
    f.cutscenes.follow(f.state.scene);
    GIANT_CHECK(!f.cutscenes.playing() && f.cutscenes.fired().empty() && f.cutscenes.dropped() == 2 && f.cutscenes.poses().empty());
    GIANT_CHECK(f.cutscenes.run_fired(f.commands) == 0 && f.heard.names.empty());

    // stop_cutscene drops what waits (counted).
    const world::EntityId id2 = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id2)).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok && f.run("step_cutscene", {{"seconds", 4.5}}).ok);
    GIANT_CHECK(f.run("stop_cutscene").ok && f.cutscenes.fired().empty() && f.cutscenes.dropped() == 2);
    // Playing another drops the one before's (counted as the new one's).
    Json other = walk(id2);
    other["name"] = "other";
    GIANT_CHECK(f.run("set_cutscene", other).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok && f.run("step_cutscene", {{"seconds", 4.5}}).ok);
    ai::CommandResult r = f.run("play_cutscene", {{"name", "other"}});
    GIANT_CHECK(r.ok && r.value["dropped"] == 2 && r.value["queued"] == 0);
    // Its end reached: what it passed on the way still runs.
    GIANT_CHECK(f.run("step_cutscene", {{"seconds", 20}}).ok && !f.cutscenes.playing() && f.cutscenes.fired().size() == 5);
    f.cutscenes.follow(f.state.scene); // (the same scene: kept)
    GIANT_CHECK(f.cutscenes.run_fired(f.commands) == 5 && f.heard.names.size() == 5);
}

GIANT_TEST("cutscene playing: events run 32 a frame, in order, the rest the frames after") {
    Fixture f;
    Json sounds = Json::array();
    for (int i = 0; i < 100; ++i) sounds.push_back({{"t", 0.5}, {"sound", "s" + std::to_string(i)}, {"at", {0, 0, 0}}, {"rate", 2}});
    GIANT_CHECK(f.run("set_cutscene", {{"name", "chatter"}, {"seconds", 1}, {"sounds", sounds}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "chatter"}}).ok);
    f.frame(0.6);
    GIANT_CHECK(f.heard.names.size() == CutsceneState::k_events_per_frame);
    GIANT_CHECK(f.run("get_cutscene_state").value["queued"] == 100 - CutsceneState::k_events_per_frame);
    for (int i = 0; i < 3; ++i) f.frame(0.0);
    GIANT_CHECK(f.heard.names.size() == 100 && f.cutscenes.fired().empty() && f.cutscenes.dropped() == 0);
    for (int i = 0; i < 100; ++i) GIANT_CHECK(f.heard.args[static_cast<usize>(i)]["sound"] == "s" + std::to_string(i));
    GIANT_CHECK(f.heard.args[0]["rate"] == 2.0); // (rate given: passed on)
}

GIANT_TEST("cutscene playing: held at its end, an edit with other end events does not fire them again; undo and redo follow") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    Json held = walk(id);
    held["end"] = "hold";
    GIANT_CHECK(f.run("set_cutscene", held).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(20.0);
    GIANT_CHECK(f.cutscenes.held() && f.heard.names.size() == 5);
    GIANT_CHECK(f.cutscenes.drives_camera() && !f.cutscenes.locks_player()); // (held: the player is free again)
    // Shorter (8 s): it ends at 8 now, held; what lies at or before 8 was passed.
    held["seconds"] = 8;
    held["camera"][1]["t"] = 8;
    held["tracks"][0]["keys"][1]["t"] = 8;
    held["sounds"][2]["t"] = 8;
    GIANT_CHECK(f.run("set_cutscene", held).ok);
    GIANT_CHECK(f.cutscenes.held() && f.cutscenes.time() == 8.0);
    for (int i = 0; i < 3; ++i) f.frame(1.0);
    GIANT_CHECK(f.heard.names.size() == 5);
    // Undone: the copy playing is the one before (10 s), still held at 8.
    GIANT_CHECK(f.run("undo").ok && f.cutscenes.cutscene().seconds == 10.0 && f.cutscenes.time() == 8.0);
    GIANT_CHECK(f.run("redo").ok && f.cutscenes.cutscene().seconds == 8.0);
    // Removed again (redone) while it plays: stopped, the view handed back (each part someone set since kept).
    f.state.camera.position = {1, 2, 3};
    f.state.camera.vertical_fov_degrees = 45.0f;
    GIANT_CHECK(f.run("remove_cutscene", {{"name", "walk"}}).ok && f.run("undo").ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok && f.state.camera.vertical_fov_degrees == 50.0f);
    GIANT_CHECK(f.run("redo").ok && !f.cutscenes.playing());
    GIANT_CHECK(f.state.camera.position == DVec3(1, 2, 3) && f.state.camera.vertical_fov_degrees == 45.0f);
}

GIANT_TEST("cutscene playing: the view handed back part by part (play rewrites where it is and looks, not its field of view)") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    f.state.camera.position = {100, 50, 100};
    f.state.camera.yaw_degrees = 33.0f;
    f.state.camera.pitch_degrees = 4.0f;
    f.state.camera.vertical_fov_degrees = 60.0f;
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok && f.state.camera.vertical_fov_degrees == 50.0f);
    // As play does each frame: its eyes written before the cutscene drives over them.
    for (int i = 0; i < 30 && f.cutscenes.playing(); ++i) {
        f.state.camera.position = {7, 1.7, static_cast<double>(i)};
        f.state.camera.yaw_degrees = 90.0f;
        f.state.camera.pitch_degrees = -3.0f;
        f.frame(0.5);
    }
    GIANT_CHECK(!f.cutscenes.playing());
    // Its end: the field of view as it was; where it is and looks as play left them.
    GIANT_CHECK(f.state.camera.vertical_fov_degrees == 60.0f);
    GIANT_CHECK(f.state.camera.position == DVec3(7, 1.7, 19) && f.state.camera.yaw_degrees == 90.0f && f.state.camera.pitch_degrees == -3.0f);
    // The editor's camera, left alone meanwhile: every part handed back.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(3.0);
    GIANT_CHECK(f.run("stop_cutscene").ok);
    GIANT_CHECK(f.state.camera.position == DVec3(7, 1.7, 19) && f.state.camera.yaw_degrees == 90.0f &&
                f.state.camera.pitch_degrees == -3.0f && f.state.camera.vertical_fov_degrees == 60.0f);
}

GIANT_TEST("cutscene playing: a grown entity on a track is grown where the track has it") {
    Fixture f;
    const world::EntityId id = f.entity({5, 0, 5});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok && f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(5.0);
    GrowthState growth;
    GIANT_CHECK(growth.grow(f.state.scene, id, 3.0f, 0.0).empty());
    // (As main: the cutscene's poses first among those under it.)
    growth.place(f.state.scene, {&f.cutscenes.poses()}, nullptr);
    const world::Transform& grown = growth.poses().at(id);
    GIANT_CHECK(near(grown.position.x, 5.0, 1e-6) && near(grown.position.z, 0.0, 1e-6) && near(grown.scale.y, 3.0, 1e-6));
}

GIANT_TEST("cutscene key commands: one key put, replaced or taken out; the camera keyed where it is; undone one step each") {
    Fixture f;
    const world::EntityId id = f.entity({1, 0, 1});
    const world::EntityId other = f.entity({2, 0, 2});
    GIANT_CHECK(f.run("set_cutscene", {{"name", "shot"}, {"seconds", 10}}).ok);
    // The first camera key needs a position; then keys go in time order.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 2}}).ok);
    ai::CommandResult r = f.run("set_cutscene_key", {{"name", "shot"}, {"t", 4}, {"position", {0, 2, 0}}, {"yaw", 90}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 0 && r.value["replaced"] == false && r.value["camera_keys"] == 1);
    r = f.run("set_cutscene_key", {{"name", "shot"}, {"t", 1}, {"position", {0, 2, 10}}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 0);
    const std::vector<world::CameraKey>& camera = f.state.scene.cutscenes[0].camera; // (the list itself stays put)
    GIANT_CHECK(camera.size() == 2 && camera[0].t == 1.0 && camera[1].t == 4.0 && camera[1].yaw_degrees == 90.0f);
    // Replaced at its time: fields left out kept.
    r = f.run("set_cutscene_key", {{"name", "shot"}, {"t", 4.0000001}, {"pitch", -20}, {"ease", "smooth"}});
    GIANT_CHECK(r.ok && r.value["replaced"] == true && camera.size() == 2 && camera[1].yaw_degrees == 90.0f &&
                camera[1].pitch_degrees == -20.0f && camera[1].ease == world::CutsceneEase::smooth &&
                camera[1].position == DVec3(0, 2, 0));
    // A new key between starts where the camera is then.
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "shot"}, {"t", 2.5}, {"yaw", 45}}).ok && camera.size() == 3);
    GIANT_CHECK(camera[1].position.z > 0.0 && camera[1].position.z < 10.0 && camera[1].yaw_degrees == 45.0f);
    // The field of view on every key or none.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 2.5}, {"vertical_fov_degrees", 40}}).ok);
    // Wrong fields for the kind of key.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 3}, {"scale", {1, 1, 1}}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 3}, {"entity", id}, {"yaw", 3}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 11}, {"position", {0, 0, 0}}}).ok); // (past its end)
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "nope"}, {"t", 1}, {"position", {0, 0, 0}}}).ok);

    // A track made for an entity by its first key; a rotation given keys it on every key from then.
    r = f.run("set_cutscene_key", {{"name", "shot"}, {"t", 0}, {"entity", id}, {"position", {1, 0, 1}}});
    GIANT_CHECK(r.ok && r.value["track"] == 0 && r.value["track_key"] == 0 && r.value["tracks"] == 1);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "shot"}, {"t", 5}, {"track", 0}, {"position", {6, 0, 1}},
                                           {"rotation", {{"yaw", 90}}}}).ok);
    // (Looked up again after each edit: an edit puts a new copy in place.)
    const auto track = [&]() -> const world::EntityTrack& { return f.state.scene.cutscenes[0].tracks[0]; };
    GIANT_CHECK(track().turns && track().keys.size() == 2 && track().keys[0].rotation == Quat{} &&
                near(euler_from_quat(track().keys[1].rotation).yaw, 90.0, 1e-3));
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "shot"}, {"t", 6}, {"entity", id}, {"rotation", {0, 0, 0, 2}}}).ok &&
                track().keys.size() == 3 && track().keys[2].rotation == Quat{});
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 1}, {"entity", id + 100}, {"position", {0, 0, 0}}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 1}, {"track", 3}, {"position", {0, 0, 0}}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "shot"}, {"t", 1}, {"track", 0}, {"entity", id}}).ok);
    // get_cutscenes gives the rotation as set_entity takes it, and that is taken back.
    r = f.run("get_cutscenes", {{"name", "shot"}});
    GIANT_CHECK(r.ok && near(r.value["cutscene"]["tracks"][0]["keys"][1]["rotation"]["yaw"].get<double>(), 90.0, 1e-3));
    Json again = r.value["cutscene"];
    again["name"] = "shot_2";
    GIANT_CHECK(f.run("set_cutscene", again).ok);
    GIANT_CHECK(near(euler_from_quat(f.state.scene.cutscenes[1].tracks[0].keys[1].rotation).yaw, 90.0, 1e-3));
    GIANT_CHECK(f.run("remove_cutscene", {{"name", "shot_2"}}).ok);

    // Each a step of its own on the history, keeping that cutscene alone.
    const usize steps = f.commands.undo_names().size();
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "shot"}, {"t", 8}, {"entity", other}, {"position", {0, 0, 0}}}).ok);
    GIANT_CHECK(f.commands.undo_names().size() == steps + 1 && f.state.scene.cutscenes[0].tracks.size() == 2);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0].tracks.size() == 1);
    GIANT_CHECK(f.run("redo").ok && f.state.scene.cutscenes[0].tracks.size() == 2);

    // Taken out: a key; a track left with none goes.
    GIANT_CHECK(!f.run("remove_cutscene_key", {{"name", "shot"}, {"t", 3}}).ok);
    GIANT_CHECK(f.run("remove_cutscene_key", {{"name", "shot"}, {"t", 2.5}}).ok && f.state.scene.cutscenes[0].camera.size() == 2);
    r = f.run("remove_cutscene_key", {{"name", "shot"}, {"t", 8}, {"entity", other}});
    GIANT_CHECK(r.ok && r.value["track_removed"] == true && f.state.scene.cutscenes[0].tracks.size() == 1);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0].tracks.size() == 2);

    // The camera keyed where it is (its yaw wrapped, its pitch kept in range).
    f.state.camera.position = {3, 4, 5};
    f.state.camera.yaw_degrees = 400.0f;
    f.state.camera.pitch_degrees = 10.0f;
    r = f.run("key_camera_here", {{"name", "shot"}, {"t", 7}, {"ease", "smooth"}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 2 && r.value["replaced"] == false);
    const world::CameraKey& here = f.state.scene.cutscenes[0].camera[2];
    GIANT_CHECK(here.position == DVec3(3, 4, 5) && near(here.yaw_degrees, 40.0, 1e-3) && here.pitch_degrees == 10.0f &&
                here.fov_degrees == 0.0f && here.ease == world::CutsceneEase::smooth);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0].camera.size() == 2);
    // With its field of view: on a cutscene of its own (every key or none).
    GIANT_CHECK(f.run("set_cutscene", {{"name", "wide"}, {"seconds", 2}}).ok);
    f.state.camera.vertical_fov_degrees = 70.0f;
    GIANT_CHECK(f.run("key_camera_here", {{"name", "wide"}, {"t", 0}, {"fov", true}}).ok);
    GIANT_CHECK(f.run("key_camera_here", {{"name", "wide"}, {"t", 1}}).ok); // (as the others: with it)
    GIANT_CHECK(f.state.scene.cutscenes[1].camera[1].fov_degrees == 70.0f);

    // The one playing follows a key edit at its time.
    GIANT_CHECK(f.run("play_cutscene", {{"name", "shot"}, {"from", 4}}).ok);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "shot"}, {"t", 4}, {"position", {0, 9, 0}}}).ok);
    GIANT_CHECK(f.cutscenes.time() == 4.0 && f.cutscenes.cutscene().camera[1].position.y == 9.0);
}

GIANT_TEST("cutscene playing: the player held still, a skip, key binds and the live snapshot") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    ai::CommandResult r = f.run("play_cutscene", {{"name", "walk"}});
    GIANT_CHECK(r.value["lock_player"] == true && r.value["skippable"] == true && f.cutscenes.locks_player());
    GIANT_CHECK(f.run("stop_cutscene", {{"skip", true}}).value["stopped"] == "walk");
    r = f.run("play_cutscene", {{"name", "walk"}, {"lock_player", false}, {"skippable", false}});
    GIANT_CHECK(r.value["lock_player"] == false && !f.cutscenes.locks_player() && !f.cutscenes.skippable());
    // Not skippable: a skip leaves it; a plain stop does not.
    GIANT_CHECK(f.run("stop_cutscene", {{"skip", true}}).value["stopped"].is_null() && f.cutscenes.playing());
    GIANT_CHECK(f.run("stop_cutscene").value["stopped"] == "walk");
    // Its state says how it was played, also once it has ended (not playing: no skip, but played skippable).
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.value["playing"] == false && r.value["lock_player"] == false && r.value["skippable"] == false);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    f.frame(11.0); // (past its end: stopped)
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.value["playing"] == false && !f.cutscenes.skippable());
    GIANT_CHECK(r.value["lock_player"] == true && r.value["skippable"] == true);
    // A game may bind them to keys.
    GIANT_CHECK(key_may_run("play_cutscene") && key_may_run("stop_cutscene"));
    // What it holds, in the live snapshot's rows.
    std::vector<LiveRow> rows;
    LiveReport report(rows, "cutscenes");
    f.cutscenes.report_live(report);
    GIANT_CHECK(std::any_of(rows.begin(), rows.end(), [](const LiveRow& row) { return row.name == "cutscene events waiting"; }));
}

namespace {

// The yaw and pitch from `from` towards `to` (as set_camera's look_at).
void facing(const DVec3& from, const DVec3& to, float& yaw, float& pitch) {
    const DVec3 d = to - from;
    yaw = radians_to_degrees(static_cast<float>(std::atan2(-d.x, -d.z)));
    pitch = radians_to_degrees(static_cast<float>(std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z))));
}

bool same_angle(float a, float b, double eps = 1e-3) { return std::fabs(std::remainder(static_cast<double>(a) - b, 360.0)) <= eps; }

} // namespace

GIANT_TEST("cutscene look_at: the camera faces a tracked entity where it is drawn, a point, a grown one's drawn pose; round trip") {
    Fixture f;
    const world::EntityId walker = f.entity({0, 0, 0});
    const world::EntityId statue = f.entity({50, 4, -20});
    Json c = walk(walker);
    c.erase("clips");
    c.erase("sounds");
    c["camera"][0]["look_at"] = walker;
    c["camera"][1]["look_at"] = walker;
    ai::CommandResult r = f.run("set_cutscene", c);
    GIANT_CHECK(r.ok);
    // In full as set_cutscene takes it, and the same again from that.
    r = f.run("get_cutscenes", {{"name", "walk"}});
    GIANT_CHECK(r.ok && r.value["cutscene"]["camera"][0]["look_at"] == walker && r.value["missing"] == Json::array());
    Json again = r.value["cutscene"];
    again["name"] = "walk_2";
    GIANT_CHECK(f.run("set_cutscene", again).ok && f.state.scene.cutscenes[1].camera == f.state.scene.cutscenes[0].camera);
    GIANT_CHECK(f.state.scene.cutscenes[0].camera[1].look_at.kind == world::CameraLook::Kind::entity);

    // Played: at each frame the view faces where the track draws the walker (its yaw and pitch keys unused).
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    for (int i = 0; i < 40; ++i) {
        f.frame(0.25);
        if (!f.cutscenes.playing()) break;
        const world::Transform& drawn = f.cutscenes.poses().at(walker);
        float yaw = 0.0f, pitch = 0.0f;
        facing(f.state.camera.position, drawn.position, yaw, pitch);
        GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
        GIANT_CHECK(!f.cutscenes.look_missing());
    }
    // A point, as the cutscene's own look_at for keys without one.
    c["camera"][0].erase("look_at");
    c["camera"][1].erase("look_at");
    c["look_at"] = {5, 1, -40};
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 3.0}, {"speed", 0}}).ok);
    f.frame(0.0);
    float yaw = 0.0f, pitch = 0.0f;
    facing(f.state.camera.position, {5, 1, -40}, yaw, pitch);
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
    // An entity not on a track, drawn elsewhere (grown, a body thrown): faced where it is drawn.
    c["look_at"] = statue;
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    DrawnPoseMaps::Map grown;
    grown[statue] = world::Transform{{60, 30, -25}, {}, {5, 5, 5}};
    f.cutscenes.drawn_poses.grown = &grown;
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 3.0}, {"speed", 0}}).ok);
    f.frame(0.0);
    facing(f.state.camera.position, {60, 30, -25}, yaw, pitch);
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
    f.cutscenes.drawn_poses = {};
    GIANT_CHECK(f.run("stop_cutscene").ok);
    f.frame(0.0);
    // Saved with the scene, as given.
    GIANT_CHECK(f.state.scene.cutscenes[0].look_at == (world::CameraLook{world::CameraLook::Kind::entity, statue, {}, std::nullopt}));
}

GIANT_TEST("cutscene look_at: set_cutscene_key sets, changes and clears it; one not in the scene refused, or missing when it goes") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0});
    Json c = walk(a);
    c.erase("clips");
    c.erase("sounds");
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    // An entity, a point, null (off); undoable each.
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", a}}).ok);
    const auto key0 = [&] { return f.state.scene.cutscenes[0].camera[0]; };
    GIANT_CHECK(key0().look_at == (world::CameraLook{world::CameraLook::Kind::entity, a, {}, std::nullopt}));
    {
        // (Its yaw and pitch now the way it faces a: taking the look off later keeps the view.)
        const CutsceneLookTargets targets(f.state.scene, DrawnPoseMaps{}, nullptr, &f.state.scene.cutscenes[0]);
        const world::CameraPose p = world::sample_camera(f.state.scene.cutscenes[0], 0.0, &targets);
        GIANT_CHECK(same_angle(key0().yaw_degrees, p.yaw_degrees) && near(key0().pitch_degrees, p.pitch_degrees, 1e-4));
        GIANT_CHECK(!same_angle(key0().yaw_degrees, 359.0f));
    }
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", {1, 2, 3}}}).ok);
    GIANT_CHECK(key0().look_at.kind == world::CameraLook::Kind::point && key0().look_at.point == DVec3(1, 2, 3));
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"position", {0, 3, 10}}}).ok); // (left out: kept)
    GIANT_CHECK(key0().look_at.kind == world::CameraLook::Kind::point);
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", nullptr}}).ok);
    GIANT_CHECK(!key0().look_at.on());
    GIANT_CHECK(f.run("undo").ok && key0().look_at.kind == world::CameraLook::Kind::point);
    // Refused: an entity not in the scene, on a track's key, a point out of reach, something else.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", 999}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"entity", a}, {"look_at", a}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", {0, 0, 1e9}}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", "her"}}).ok);
    Json bad = c;
    bad["camera"][1]["look_at"] = 999;
    ai::CommandResult r = f.run("set_cutscene", bad);
    GIANT_CHECK(!r.ok && r.error.find("999") != std::string::npos);
    bad = c;
    bad["look_at"] = 998;
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);

    // The entity looked at goes: the key's own yaw and pitch, said missing (get_cutscenes and the state).
    const world::EntityId b = f.entity({20, 0, 0});
    GIANT_CHECK(f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0}, {"look_at", b}}).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"speed", 0}}).ok);
    f.frame(0.0);
    GIANT_CHECK(!f.cutscenes.look_missing() && !same_angle(f.state.camera.yaw_degrees, 359.0f));
    const float faced_yaw = f.state.camera.yaw_degrees, faced_pitch = f.state.camera.pitch_degrees;
    GIANT_CHECK(f.run("delete_entities", {{"ids", {b}}}).ok);
    f.frame(0.0);
    // (Its own yaw and pitch: those baked when b was set, so the view stays.)
    GIANT_CHECK(f.cutscenes.look_missing() && same_angle(f.state.camera.yaw_degrees, faced_yaw) &&
                near(f.state.camera.pitch_degrees, faced_pitch, 1e-3));
    r = f.run("get_cutscene_state");
    GIANT_CHECK(r.ok && r.value["look_missing"] == true);
    r = f.run("get_cutscenes");
    GIANT_CHECK(r.ok && r.value["cutscenes"][0]["missing"] == Json::array({b}));
}

GIANT_TEST("cutscene look_at: entities faced where the renderer draws them (grown, the track, physics, ragdolls, walkers, swing), aimed again before drawing") {
    // The one order, for the renderer and the camera alike.
    const world::EntityId id = 7;
    DrawnPoseMaps::Map grown, track, physics, ragdolls, walkers, swings;
    const auto at = [](double x) { return world::Transform{{x, 0, 0}, {}, {1, 1, 1}}; };
    DrawnPoseMaps maps{&grown, &track, &physics, &ragdolls, &walkers, &swings};
    GIANT_CHECK(drawn_pose(maps, id) == nullptr);
    swings[id] = at(6);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 6.0);
    walkers[id] = at(5);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 5.0);
    ragdolls[id] = at(4);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 4.0);
    physics[id] = at(3);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 3.0);
    track[id] = at(2);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 2.0);
    grown[id] = at(1);
    GIANT_CHECK(drawn_pose(maps, id)->position.x == 1.0);

    // Played: a tracked entity faced on its track over a physics pose; grown, where it is grown.
    Fixture f;
    const world::EntityId walker = f.entity({0, 0, 0});
    Json c = walk(walker);
    c.erase("clips");
    c.erase("sounds");
    c["look_at"] = walker;
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    DrawnPoseMaps::Map body, big;
    body[walker] = world::Transform{{-30, 0, -30}, {}, {1, 1, 1}};
    f.cutscenes.drawn_poses.physics = &body;
    f.cutscenes.drawn_poses.grown = &big;
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 5.0}, {"speed", 0}}).ok);
    f.frame(0.0);
    float yaw = 0.0f, pitch = 0.0f;
    facing(f.state.camera.position, f.cutscenes.poses().at(walker).position, yaw, pitch);
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
    // Grown after the cutscene posed it (GrowthState::place runs as the frame is drawn): aim faces it there
    // in that same frame, nothing else moved.
    big[walker] = world::Transform{{5, 12, -20}, {}, {6, 6, 6}};
    const double time = f.cutscenes.time();
    f.cutscenes.aim(f.state.scene);
    f.cutscenes.apply_camera(f.state.camera);
    facing(f.state.camera.position, {5, 12, -20}, yaw, pitch);
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
    GIANT_CHECK(f.cutscenes.time() == time && f.cutscenes.poses().at(walker).position.x == 5.0);
    // Not playing: aim does nothing.
    GIANT_CHECK(f.run("stop_cutscene").ok);
    f.frame(0.0);
    const float handed_back = f.state.camera.yaw_degrees;
    f.cutscenes.aim(f.state.scene);
    GIANT_CHECK(!f.cutscenes.look_missing() && f.state.camera.yaw_degrees == handed_back);
    f.cutscenes.drawn_poses = {};
}

GIANT_TEST("cutscene look_at: a new key faces as the camera does there and looks at what the key before it does; set or cleared, its facing kept") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0});
    const world::EntityId statue = f.entity({4, 3, -30});
    Json c = walk(a);
    c.erase("clips");
    c.erase("sounds");
    c["camera"][0]["look_at"] = statue;
    c["camera"][1]["look_at"] = a;
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    const auto cut = [&] { return f.state.scene.cutscenes[0]; };
    const auto pose_at = [&](double t) {
        const world::Cutscene now = cut();
        const CutsceneLookTargets targets(f.state.scene, DrawnPoseMaps{}, nullptr, &now);
        return world::sample_camera(now, t, &targets);
    };
    const world::CameraPose before = pose_at(4.0);
    ai::CommandResult r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 4.0}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 1 && r.value["looks_at"] == statue);
    const world::CameraKey made = cut().camera[1];
    GIANT_CHECK(made.look_at.kind == world::CameraLook::Kind::entity && made.look_at.entity == statue);
    GIANT_CHECK(same_angle(made.yaw_degrees, before.yaw_degrees) && near(made.pitch_degrees, before.pitch_degrees, 1e-3));
    GIANT_CHECK(made.position == before.position);
    // Cleared: it keeps facing the statue (its yaw and pitch, baked), so the view there is unchanged.
    const world::CameraPose looking = pose_at(4.0);
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 4.0}, {"look_at", nullptr}});
    GIANT_CHECK(r.ok && r.value["looks_at"].is_null() && !cut().camera[1].look_at.on());
    const world::CameraPose cleared = pose_at(4.0);
    GIANT_CHECK(same_angle(cleared.yaw_degrees, looking.yaw_degrees) && near(cleared.pitch_degrees, looking.pitch_degrees, 1e-3));
    // Set on a key: baked too (its yaw and pitch face it), unless given.
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 4.0}, {"look_at", a}});
    float yaw = 0.0f, pitch = 0.0f;
    facing(cut().camera[1].position, {4, 0, 0}, yaw, pitch); // (a on its track at 4 s)
    GIANT_CHECK(r.ok && same_angle(cut().camera[1].yaw_degrees, yaw) && near(cut().camera[1].pitch_degrees, pitch, 1e-3));
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 4.0}, {"look_at", statue}, {"yaw", 12.0}});
    GIANT_CHECK(r.ok && cut().camera[1].yaw_degrees == 12.0f);
    // A first key before every other: nothing before it to look at.
    GIANT_CHECK(f.run("remove_cutscene_key", {{"name", "walk"}, {"t", 0.0}}).ok);
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 1.0}});
    GIANT_CHECK(r.ok && r.value["camera_key"] == 0 && !cut().camera[0].look_at.on());
}

GIANT_TEST("cutscene look_at: key_camera_here keys the view as seen (look off, own under the cutscene's), keep_look keeps it; offsets and own by command") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0});
    Json c = walk(a);
    c.erase("clips");
    c.erase("sounds");
    c["camera"][0]["look_at"] = a;
    GIANT_CHECK(f.run("set_cutscene", c).ok);
    const auto key0 = [&] { return f.state.scene.cutscenes[0].camera[0]; };
    f.state.camera.position = {1, 2, 3};
    f.state.camera.yaw_degrees = 30.0f;
    f.state.camera.pitch_degrees = -10.0f;
    ai::CommandResult r = f.run("key_camera_here", {{"name", "walk"}, {"t", 0.0}});
    GIANT_CHECK(r.ok && r.value["replaced"] == true && r.value["looks_at"].is_null());
    GIANT_CHECK(!key0().look_at.on() && key0().yaw_degrees == 30.0f && key0().pitch_degrees == -10.0f);
    // keep_look: kept.
    GIANT_CHECK(f.run("undo").ok && key0().look_at.entity == a);
    r = f.run("key_camera_here", {{"name", "walk"}, {"t", 0.0}, {"keep_look", true}});
    GIANT_CHECK(r.ok && r.value["looks_at"] == a && key0().look_at.entity == a);
    // Under a cutscene-wide look_at: own, so the key keeps the view seen.
    GIANT_CHECK(f.run("change_cutscene", {{"name", "walk"}, {"look_at", a}}).ok);
    r = f.run("key_camera_here", {{"name", "walk"}, {"t", 0.0}});
    GIANT_CHECK(r.ok && r.value["looks_at"].is_null() && key0().look_at.kind == world::CameraLook::Kind::own);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"speed", 0}}).ok);
    f.state.camera.yaw_degrees = 0.0f;
    f.frame(0.0);
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, 30.0f) && near(f.state.camera.pitch_degrees, -10.0, 1e-4));
    GIANT_CHECK(f.run("stop_cutscene").ok);
    // The key at 10 has none of its own: it faces the cutscene's (set_cutscene_key says so).
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 10.0}, {"ease", "linear"}});
    GIANT_CHECK(r.ok && r.value["looks_at"] == a);

    // {entity, offset}: aimed that far from it; saved and listed as given.
    r = f.run("set_cutscene_key", {{"name", "walk"}, {"t", 10.0}, {"look_at", {{"entity", a}, {"offset", {0, 1.7, 0}}}}});
    GIANT_CHECK(r.ok && r.value["looks_at"] == Json({{"entity", a}, {"offset", {0.0, 1.7, 0.0}}}));
    GIANT_CHECK(f.state.scene.cutscenes[0].camera[1].look_at.offset == DVec3(0, 1.7, 0));
    r = f.run("get_cutscenes", {{"name", "walk"}});
    GIANT_CHECK(r.ok && r.value["cutscene"]["camera"][1]["look_at"]["offset"] == Json::array({0.0, 1.7, 0.0}));
    Json again = r.value["cutscene"];
    again["name"] = "walk_2";
    GIANT_CHECK(f.run("set_cutscene", again).ok && f.state.scene.cutscenes[1].camera == f.state.scene.cutscenes[0].camera);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"from", 10.0}, {"speed", 0}}).ok);
    f.frame(0.0);
    float yaw = 0.0f, pitch = 0.0f;
    facing(f.state.camera.position, DVec3{10, 1.7, 0}, yaw, pitch); // (a at the track's end)
    GIANT_CHECK(same_angle(f.state.camera.yaw_degrees, yaw) && near(f.state.camera.pitch_degrees, pitch, 1e-3));
    GIANT_CHECK(f.run("stop_cutscene").ok);
    // Refused: a word other than own, own on the cutscene, an offset without an entity.
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0.0}, {"look_at", "him"}}).ok);
    GIANT_CHECK(!f.run("change_cutscene", {{"name", "walk"}, {"look_at", "own"}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0.0}, {"look_at", {{"offset", {0, 1, 0}}}}}).ok);
    GIANT_CHECK(!f.run("set_cutscene_key", {{"name", "walk"}, {"t", 0.0}, {"look_at", {{"entity", 999}}}}).ok);
}

GIANT_TEST("cutscene look_at: change_cutscene sets and clears the cutscene's own, one small undo step") {
    Fixture f;
    const world::EntityId a = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(a)).ok);
    const auto look = [&] { return f.state.scene.cutscenes[0].look_at; };
    ai::CommandResult r = f.run("change_cutscene", {{"name", "walk"}, {"look_at", a}});
    GIANT_CHECK(r.ok && r.value["changed"] == true && look().kind == world::CameraLook::Kind::entity && look().entity == a);
    GIANT_CHECK(f.state.scene.cutscenes[0].seconds == 10.0); // (the rest as it was)
    r = f.run("change_cutscene", {{"name", "walk"}, {"look_at", a}});
    GIANT_CHECK(r.ok && r.value["changed"] == false);
    r = f.run("change_cutscene", {{"name", "walk"}, {"look_at", {1, 2, 3}}, {"end", "loop"}});
    GIANT_CHECK(r.ok && look().kind == world::CameraLook::Kind::point && f.state.scene.cutscenes[0].end == world::CutsceneEnd::loop);
    GIANT_CHECK(f.run("change_cutscene", {{"name", "walk"}, {"look_at", nullptr}}).ok && !look().on());
    GIANT_CHECK(f.run("undo").ok && look().kind == world::CameraLook::Kind::point);
    GIANT_CHECK(f.run("undo").ok && look().entity == a && f.state.scene.cutscenes[0].end == world::CutsceneEnd::stop);
    GIANT_CHECK(f.run("redo").ok && look().kind == world::CameraLook::Kind::point);
    // An entity not in the scene, a point out of reach: refused, nothing changed.
    GIANT_CHECK(!f.run("change_cutscene", {{"name", "walk"}, {"look_at", 999}}).ok);
    GIANT_CHECK(!f.run("change_cutscene", {{"name", "walk"}, {"look_at", {0, 0, 1e9}}}).ok);
    GIANT_CHECK(look().kind == world::CameraLook::Kind::point);
}

GIANT_TEST("cutscene look_at: a skinned character is aimed at the middle of its body, unless an offset is given") {
    Fixture f;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "giant_cutscene_look_tests";
    std::filesystem::create_directories(dir);
    const std::filesystem::path path = dir / "person.glb";
    const std::vector<u8> bytes = geometry::testing::skinned_person();
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const ai::CommandResult made = f.run("create_entity", {{"shape", "mesh"}, {"mesh", path.generic_string()}, {"position", {3, 0, -4}},
                                                           {"scale", {2, 2, 2}}});
    GIANT_CHECK(made.ok);
    if (!made.ok) return;
    const world::EntityId id = made.value["id"].get<world::EntityId>();
    const world::Entity* e = f.state.scene.find(id);
    GIANT_CHECK(e != nullptr);
    if (e == nullptr) return;
    (void)f.meshes.load(e->mesh);
    const MeshLibrary::Mesh* mesh = f.meshes.find_normalized(e->mesh);
    GIANT_CHECK(mesh != nullptr && mesh->skinned != nullptr && mesh->box_min.y < mesh->box_max.y);
    if (mesh == nullptr) return;
    const double middle = 0.5 * static_cast<double>(mesh->box_min.y + mesh->box_max.y) * 2.0;
    const CutsceneLookTargets targets(f.state.scene, DrawnPoseMaps{}, &f.meshes);
    const std::optional<DVec3> centre = targets.look_target(id, 0.0, true);
    GIANT_CHECK(centre && near(centre->y, middle, 1e-4) && middle > 0.1);
    const std::optional<DVec3> origin = targets.look_target(id, 0.0, false);
    GIANT_CHECK(origin && *origin == DVec3(3, 0, -4));
    // Not skinned (a cube), or no meshes known: its origin.
    const world::EntityId cube = f.entity({1, 1, 1});
    GIANT_CHECK(targets.look_target(cube, 0.0, true) == DVec3(1, 1, 1));
    const CutsceneLookTargets blind(f.state.scene, DrawnPoseMaps{}, nullptr);
    GIANT_CHECK(blind.look_target(id, 0.0, true) == DVec3(3, 0, -4));
}

GIANT_TEST("cutscene markers: many moved or taken out in one undo step; copied as text and pasted elsewhere") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    const world::EntityId other = f.entity({5, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    const world::Cutscene before = f.state.scene.cutscenes[0];
    // Moved: the first camera key, the track's first key, the first clip and the "boom" sound, 1 s on.
    Json markers = {{{"camera_key", 0}}, {{"track", 0}, {"track_key", 0}}, {{"clip_event", 0}}, {{"sound_event", 1}}, {{"clip_event", 0}}};
    ai::CommandResult r = f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", markers}, {"shift", 1.0}});
    GIANT_CHECK(r.ok);
    const world::Cutscene& c = f.state.scene.cutscenes[0];
    GIANT_CHECK(near(c.camera[0].t, 1.0) && near(c.tracks[0].keys[0].t, 1.0) && near(c.clips[0].t, 3.0) && c.clips[0].clip == "wave");
    GIANT_CHECK(near(c.sounds[1].t, 6.0) && c.sounds[1].sound == "boom");
    // Their new places, in the order named (sorted, each once: the clip named twice counts once).
    GIANT_CHECK(r.value["markers"].size() == 4 && r.value["markers"][0] == Json({{"camera_key", 0}}) &&
                r.value["markers"][3] == Json({{"sound_event", 1}}));
    // One undo step puts them all back.
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0] == before);
    GIANT_CHECK(f.run("redo").ok && near(f.state.scene.cutscenes[0].clips[0].t, 3.0));
    GIANT_CHECK(f.run("undo").ok);
    // A sound moved past another changes places: "hello" (4 s) to 5.5 s goes after "boom" (5 s).
    r = f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"sound_event", 0}}}}, {"shift", 1.5}});
    GIANT_CHECK(r.ok && r.value["markers"][0] == Json({{"sound_event", 1}}) && f.state.scene.cutscenes[0].sounds[1].sound == "hello");
    GIANT_CHECK(f.run("undo").ok);
    // Refused: past the end, onto a key not moved, nothing to move, neither or both of shift and remove, a place not there.
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 1}}}}, {"shift", 0.5}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}}}, {"shift", 10.0}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}}}, {"shift", 0.0}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}}}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}}}, {"shift", 1.0}, {"remove", true}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 2}}}}, {"shift", 1.0}}).ok);
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"track", 0}}}}, {"shift", 1.0}}).ok);
    GIANT_CHECK(f.state.scene.cutscenes[0] == before);
    // Both camera keys moved back together: the first would go before 0.
    GIANT_CHECK(!f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}, {{"camera_key", 1}}}}, {"shift", -1.0}}).ok);
    // A clip moved onto another's time goes after it (as move_cutscene_event puts one): "wave" (2 s) to 6 s, after "sit".
    r = f.run("edit_cutscene_markers", {{"name", "walk"}, {"markers", {{{"clip_event", 0}}}}, {"shift", 4.0}});
    GIANT_CHECK(r.ok && f.state.scene.cutscenes[0].clips[1].clip == "wave" && r.value["markers"][0] == Json({{"clip_event", 1}}));
    GIANT_CHECK(f.run("undo").ok);

    // Taken out: both track keys (the track goes), a clip and a sound; one undo step.
    r = f.run("edit_cutscene_markers", {{"name", "walk"},
                                        {"markers", {{{"track", 0}, {"track_key", 0}}, {{"track", 0}, {"track_key", 1}}, {{"clip_event", 1}}, {{"sound_event", 2}}}},
                                        {"remove", true}});
    GIANT_CHECK(r.ok && r.value["removed"] == 4 && r.value["tracks_removed"] == Json::array({id}));
    GIANT_CHECK(f.state.scene.cutscenes[0].tracks.empty() && f.state.scene.cutscenes[0].clips.size() == 1 &&
                f.state.scene.cutscenes[0].sounds.size() == 2);
    GIANT_CHECK(f.run("undo").ok && f.state.scene.cutscenes[0] == before);

    // Copied: the track's keys and the first clip, as a cutscene of their own from the earliest (2 s for the clip, 0 for keys).
    r = f.run("copy_cutscene_markers", {{"name", "walk"}, {"markers", {{{"track", 0}, {"track_key", 1}}, {{"clip_event", 0}}}}});
    GIANT_CHECK(r.ok && near(r.value["from"].get<double>(), 2.0) && near(r.value["seconds"].get<double>(), 8.0) && r.value["count"] == 2);
    const Json copied = r.value["copied"];
    GIANT_CHECK(copied["tracks"].size() == 1 && copied["clips"].size() == 1 && near(copied["clips"][0]["t"].get<double>(), 0.0));
    GIANT_CHECK(f.state.scene.cutscenes[0] == before); // (copying changes nothing)
    // Pasted into another cutscene, onto another entity, at 1 s: the clip at 1, the key at 9.
    GIANT_CHECK(f.run("set_cutscene", {{"name", "other"}, {"seconds", 12}}).ok);
    r = f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 1.0}, {"markers", copied}, {"entity", other}});
    GIANT_CHECK(r.ok);
    const world::Cutscene* o = nullptr;
    for (const world::Cutscene& x : f.state.scene.cutscenes) {
        if (x.name == "other") o = &x;
    }
    GIANT_CHECK(o != nullptr && o->tracks.size() == 1 && o->tracks[0].entity == other && near(o->tracks[0].keys[0].t, 9.0));
    GIANT_CHECK(o != nullptr && o->clips.size() == 1 && o->clips[0].entity == other && near(o->clips[0].t, 1.0) && o->clips[0].clip == "wave");
    GIANT_CHECK(r.value["markers"].size() == 2);
    // Pasted again at the same place: the key replaces the one at its time, the clip goes after the one there.
    r = f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 1.0}, {"markers", copied}, {"entity", other}});
    GIANT_CHECK(r.ok && o != nullptr && o->tracks[0].keys.size() == 1 && o->clips.size() == 2);
    GIANT_CHECK(r.value["markers"].size() == 2 && r.value["markers"][1] == Json({{"clip_event", 1}}));
    GIANT_CHECK(f.run("undo").ok && o != nullptr && o->clips.size() == 1);
    // Refused: ending past its seconds, garbage, an entity not in the scene, entity with two tracks copied.
    GIANT_CHECK(!f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 5.0}, {"markers", copied}}).ok);
    GIANT_CHECK(!f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 0.0}, {"markers", {{"camera", 3}}}}).ok);
    GIANT_CHECK(!f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 0.0}, {"markers", copied}, {"entity", 999999}}).ok);
    {
        r = f.run("copy_cutscene_markers", {{"name", "walk"}, {"markers", {{{"track", 0}, {"track_key", 0}}}}});
        GIANT_CHECK(r.ok);
        Json two = r.value["copied"];
        two["tracks"].push_back(two["tracks"][0]);
        two["tracks"][1]["entity"] = other;
        GIANT_CHECK(!f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 0.0}, {"markers", two}, {"entity", id}}).ok);
        // Two copied keys that would be one: refused.
        Json close = r.value["copied"];
        close["tracks"][0]["keys"].push_back(close["tracks"][0]["keys"][0]);
        close["tracks"][0]["keys"][1]["t"] = 0.0000005;
        GIANT_CHECK(!f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 0.0}, {"markers", close}}).ok);
    }
    // Camera keys pasted keep their look and fov; at the end exactly.
    r = f.run("copy_cutscene_markers", {{"name", "walk"}, {"markers", {{{"camera_key", 0}}, {{"camera_key", 1}}}}});
    GIANT_CHECK(r.ok);
    r = f.run("paste_cutscene_markers", {{"name", "other"}, {"at", 2.0}, {"markers", r.value["copied"]}});
    GIANT_CHECK(r.ok && o != nullptr && o->camera.size() == 2 && near(o->camera[1].t, 12.0) && o->camera[1].fov_degrees == 70.0f);
}

GIANT_TEST("cutscene markers stress: every key of the largest cutscene moved, copied and pasted in one step each") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    Json keys = Json::array();
    for (usize i = 0; i < world::k_max_cutscene_keys; ++i) keys.push_back({{"t", static_cast<double>(i) * 0.1}, {"position", {0, 0, 0}}});
    Json tracks = {{{"entity", id}, {"keys", keys}}};
    GIANT_CHECK(f.run("set_cutscene", {{"name", "big"}, {"seconds", 600}, {"camera", keys}, {"tracks", tracks}}).ok);
    Json markers = Json::array();
    for (usize i = 0; i < world::k_max_cutscene_keys; ++i) {
        markers.push_back({{"camera_key", i}});
        markers.push_back({{"track", 0}, {"track_key", i}});
    }
    const auto start = std::chrono::steady_clock::now();
    ai::CommandResult r = f.run("edit_cutscene_markers", {{"name", "big"}, {"markers", markers}, {"shift", 100.0}});
    GIANT_CHECK(r.ok && r.value["markers"].size() == 2 * world::k_max_cutscene_keys);
    GIANT_CHECK(near(f.state.scene.cutscenes[0].camera.front().t, 100.0) && near(f.state.scene.cutscenes[0].tracks[0].keys.back().t, 100.0 + 102.3));
    const auto moved = std::chrono::steady_clock::now();
    r = f.run("copy_cutscene_markers", {{"name", "big"}, {"markers", markers}});
    GIANT_CHECK(r.ok);
    const auto copied_at = std::chrono::steady_clock::now();
    r = f.run("paste_cutscene_markers", {{"name", "big"}, {"at", 300.0}, {"markers", r.value["copied"]}});
    GIANT_CHECK(!r.ok); // (the camera would hold twice its cap of keys)
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto part = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("[stress] markers: %zu moved, copied and pasted in %.1f ms (move %.1f, copy %.1f, paste %.1f)\n", markers.size(), ms,
                part(start, moved), part(moved, copied_at), part(copied_at, std::chrono::steady_clock::now()));
    GIANT_CHECK(ms < 5000.0);
}

GIANT_TEST("cutscene markers: pasted keys take the track's turn where they key none; copied keys keep the cutscene's look") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    // A track that turns from 0 to 90 degrees of yaw over 10 s.
    GIANT_CHECK(f.run("set_cutscene", {{"name", "turn"}, {"seconds", 10},
                                       {"look_at", id},
                                       {"camera", {{{"t", 0}, {"position", {0, 2, 10}}}, {{"t", 10}, {"position", {5, 2, 10}}}}},
                                       {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {0, 0, 0}}, {"rotation", {{"pitch", 0}, {"yaw", 0}, {"roll", 0}}}},
                                                                              {{"t", 10}, {"position", {0, 0, 0}}, {"rotation", {{"pitch", 0}, {"yaw", 90}, {"roll", 0}}}}}}}}}}).ok);
    // A position-only key from a track that does not turn, pasted at 5 s: it turns as the track does there.
    GIANT_CHECK(f.run("set_cutscene", {{"name", "plain"}, {"seconds", 10},
                                       {"tracks", {{{"entity", id}, {"keys", {{{"t", 0}, {"position", {1, 0, 0}}}}}}}}}).ok);
    ai::CommandResult r = f.run("copy_cutscene_markers", {{"name", "plain"}, {"markers", {{{"track", 0}, {"track_key", 0}}}}});
    GIANT_CHECK(r.ok);
    r = f.run("paste_cutscene_markers", {{"name", "turn"}, {"at", 5.0}, {"markers", r.value["copied"]}});
    GIANT_CHECK(r.ok);
    const world::Cutscene& c = f.state.scene.cutscenes[0];
    GIANT_CHECK(c.tracks[0].keys.size() == 3 && c.tracks[0].keys[1].position == DVec3(1, 0, 0));
    world::TrackPose half;
    world::sample_track(world::EntityTrack{id, true, false, {c.tracks[0].keys[0], c.tracks[0].keys[2]}}, 5.0, half);
    const Quat q = c.tracks[0].keys[1].rotation;
    GIANT_CHECK(std::fabs(q.x - half.rotation.x) + std::fabs(q.y - half.rotation.y) + std::fabs(q.z - half.rotation.z) + std::fabs(q.w - half.rotation.w) < 1e-4f);
    // Camera keys with no look of their own, copied, take the cutscene's look (it looked at the entity).
    r = f.run("copy_cutscene_markers", {{"name", "turn"}, {"markers", {{{"camera_key", 0}}}}});
    GIANT_CHECK(r.ok && r.value["copied"]["camera"][0].contains("look_at"));
}
