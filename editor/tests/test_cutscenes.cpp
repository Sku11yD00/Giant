// Cutscenes in the editor (timeline piece 1): made, replaced and removed by
// command (undoable, saved with the scene), and played: the view driven and
// handed back, entities moved in the view only, clips and sounds fired once
// each as time passes them (a long step, a seek, a loop).
#include "../src/cutscene_state.h"
#include "../src/editor_commands.h"
#include "../src/mesh_library.h"

#include "giant_test.h"

#include "giant/world/cutscene.h"

#include <cmath>
#include <cstdio>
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
            {"camera", {{{"t", 0}, {"position", {0, 2, 10}}, {"yaw_degrees", 359}, {"pitch_degrees", -5}, {"fov_degrees", 50}},
                        {{"t", 10}, {"position", {10, 2, 10}}, {"yaw_degrees", 1}, {"pitch_degrees", 5}, {"fov_degrees", 70},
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
    GIANT_CHECK(r.ok && r.value["camera"].size() == 2 && r.value["camera"][1]["ease"] == "smooth");
    GIANT_CHECK(!f.run("get_cutscenes", {{"name", "nope"}}).ok);
    // What get_cutscenes gives back makes the same again.
    Json again = r.value;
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
    bad["camera"][0]["yaw_degrees"] = std::nan("");
    GIANT_CHECK(!f.run("set_cutscene", bad).ok);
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

GIANT_TEST("cutscene playing: events fire once each, across a long step, after a seek, round a loop") {
    Fixture f;
    const world::EntityId id = f.entity({0, 0, 0});
    GIANT_CHECK(f.run("set_cutscene", walk(id)).ok);
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}}).ok);
    // Small steps: each fires as time passes it, as its command.
    for (int i = 0; i < 45; ++i) f.frame(0.1);
    GIANT_CHECK(f.heard.names == std::vector<std::string>({"play_animation", "speak"}));
    GIANT_CHECK(f.heard.args[0]["id"] == id && f.heard.args[0]["clip"] == "wave" && f.heard.args[0]["blend_seconds"] == 0.5 &&
                f.heard.args[0]["loop"] == false);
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
    GIANT_CHECK(f.heard.names.size() == 5); // (sit, end; wave, hello; boom at 5 not yet)

    // step_cutscene moves by exactly its seconds; events wait for the frame to run them.
    f.heard = {};
    GIANT_CHECK(f.run("play_cutscene", {{"name", "walk"}, {"speed", 3}}).ok);
    ai::CommandResult r = f.run("step_cutscene", {{"seconds", 2.5}});
    GIANT_CHECK(r.ok && r.value["time"] == 2.5 && r.value["waiting"] == 1 && near(f.state.camera.position.x, 2.5, 0.5));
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
    // Huge steps round the loop: two passes' events at most a step, none dropped.
    for (int i = 0; i < 4; ++i) {
        f.cutscenes.update(f.state.scene, 977.0);
        GIANT_CHECK(f.cutscenes.fired().size() <= CutsceneState::k_max_fired);
        f.cutscenes.apply_camera(f.state.camera);
        f.heard = {};
        (void)f.cutscenes.run_fired(f.commands);
        f.cutscenes.clear_moved();
    }
    GIANT_CHECK(f.cutscenes.dropped() == 0 && f.cutscenes.playing() && std::isfinite(f.state.camera.position.x) &&
                std::isfinite(f.state.camera.yaw_degrees) && f.state.camera.pitch_degrees >= -89.0f &&
                f.state.camera.pitch_degrees <= 89.0f);
    for (const auto& [id, t] : f.cutscenes.poses()) {
        GIANT_CHECK(std::isfinite(t.position.x) && std::isfinite(t.rotation.w) && std::isfinite(t.scale.y));
    }
}
