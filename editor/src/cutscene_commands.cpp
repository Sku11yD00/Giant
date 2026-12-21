// Cutscene commands (timeline piece 1): cutscenes made, replaced and
// removed (scene data, saved with the scene and the world's world.json,
// undoable), and played in the view (not undoable, as play_sound is).
#include "cutscene_export.h"
#include "cutscene_state.h"
#include "editor_commands.h"
#include "timeline_rows.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/world/cutscene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Cutscene;
using Cutscenes = std::vector<Cutscene>;

DVec3 dvec3_from(const Json& j) { return {j[0].get<double>(), j[1].get<double>(), j[2].get<double>()}; }
Vec3 vec3_from(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}
Json name_schema() {
    return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_name_bytes}};
}
Json id_schema(const char* description) {
    return {{"type", "integer"}, {"minimum", 1}, {"maximum", 9007199254740991.0}, {"description", description}};
}
Json point_schema(const char* description) {
    const double reach = world::k_max_cutscene_reach;
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -reach}, {"maximum", reach}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}
Json time_schema() { return number(0, world::k_max_cutscene_seconds, "Seconds from its start, within its seconds."); }
Json ease_schema() {
    return {{"enum", {"linear", "smooth"}},
            {"description", "How it goes from this key to the next: linear (the default) or smooth (slow out of "
                            "this key and into the next)."}};
}

Json yaw_schema() { return number(-360, 360, "Which way it looks, degrees, as set_camera's: 0 down -Z, 90 to -X. Default 0."); }
Json pitch_schema() { return number(-89, 89, "Degrees, as set_camera's; up is positive. Default 0."); }
Json fov_schema() {
    return number(world::k_min_cutscene_fov, world::k_max_cutscene_fov,
                  "Vertical field of view, degrees, as set_camera's; on every key or none (none: the view's own).");
}
Json focus_schema() {
    return number(world::k_min_cutscene_focus, world::k_max_cutscene_focus,
                  "Depth of field in the shot: how far away the picture is sharp, metres (sharp within 15% of it "
                  "either side, the blur whole 1.5 times it past that, and fading when focused beyond 20 m); on "
                  "every key or none (none: the render settings'). Between keys it moves by ratio, as a lens is "
                  "pulled.");
}
Json focus_blur_schema() {
    return number(0.0, 1.0, "How strong the blur away from `focus` is (set_render_settings' dof_blur; 0: none). "
                            "Default 0.5; needs `focus`.");
}
// A camera key's (or the cutscene's) look_at: an entity's id, {entity, offset} or a point; `key`
// (a camera key's): "own" too; `clearable`: null takes it off.
Json look_at_schema(bool key, bool clearable, const char* description) {
    const double reach = world::k_max_cutscene_reach;
    Json types = Json::array({"integer", "array", "object"});
    if (key) types.push_back("string");
    if (clearable) types.push_back("null");
    Json schema = {{"type", std::move(types)},
                   {"minimum", 1},
                   {"maximum", 9007199254740991.0},
                   {"items", {{"type", "number"}, {"minimum", -reach}, {"maximum", reach}}},
                   {"minItems", 3},
                   {"maxItems", 3},
                   {"additionalProperties", false},
                   {"required", {"entity"}},
                   {"properties",
                    {{"entity", id_schema("The entity looked at.")},
                     {"offset", point_schema("Aimed this far from its position, world metres [x, y, z] (default: the "
                                             "middle of a skinned character's body, else its position).")}}},
                   {"description", description}};
    if (key) {
        schema["minLength"] = 3;
        schema["maxLength"] = 3;
    }
    return schema;
}

Json rotation_schema() {
    return {{"type", {"object", "array"}},
            {"additionalProperties", false},
            {"properties",
             {{"pitch", number(-360, 360, "Degrees about X (tilt up).")},
              {"yaw", number(-360, 360, "Degrees about Y (turn left).")},
              {"roll", number(-360, 360, "Degrees about Z.")}}},
            {"items", {{"type", "number"}}},
            {"minItems", 4},
            {"maxItems", 4},
            {"description", "{pitch, yaw, roll} degrees, as create_entity and set_entity take an entity's (applied yaw, "
                            "then pitch, then roll), or a quaternion [x, y, z, w] as the scene file keeps it; on every "
                            "key of the track or none (none: its own)."}};
}
Json scale_schema() {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", 0.0001}, {"maximum", 1e6}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", "On every key of the track or none (none: its own)."}};
}

Json cutscene_properties() {
    const Json camera_key = {{"type", "object"},
                             {"additionalProperties", false},
                             {"required", {"t", "position"}},
                             {"properties",
                              {{"t", time_schema()},
                               {"position", point_schema("Where the camera is, world metres [x, y, z].")},
                               {"yaw", yaw_schema()},
                               {"pitch", pitch_schema()},
                               {"vertical_fov_degrees", fov_schema()},
                               {"focus", focus_schema()},
                               {"focus_blur", focus_blur_schema()},
                               {"ease", ease_schema()},
                               {"look_at", look_at_schema(true, false, "What it looks at: an entity's id (where it is drawn at "
                                                                       "that moment), {entity, offset}, or a point [x, y, z]; its "
                                                                       "yaw and pitch then unused; or \"own\": its yaw and pitch "
                                                                       "under the cutscene's look_at. Default: the cutscene's "
                                                                       "look_at, or none.")}}}};
    const Json entity_key = {{"type", "object"},
                             {"additionalProperties", false},
                             {"required", {"t", "position"}},
                             {"properties",
                              {{"t", time_schema()},
                               {"position", point_schema("Where the entity stands, world metres.")},
                               {"rotation", rotation_schema()},
                               {"scale", scale_schema()},
                               {"ease", ease_schema()}}}};
    return {
        {"name", name_schema()},
        {"seconds", number(world::k_min_cutscene_seconds, world::k_max_cutscene_seconds, "Its length, 0.01 to 600.")},
        {"end", {{"enum", {"stop", "hold", "loop"}},
                 {"description", "At its end: stop (the default: the view handed back, its entities back where the "
                                 "scene has them), hold (its last moment until stop_cutscene) or loop."}}},
        {"look_at", look_at_schema(false, false, "What camera keys without their own look_at look at: an entity's id, "
                                                 "{entity, offset} or a point [x, y, z]. Default none (their yaw and pitch).")},
        {"camera", {{"type", "array"},
                    {"maxItems", world::k_max_cutscene_keys},
                    {"items", camera_key},
                    {"description", "The camera's keys in time order, each later than the one before; it runs through "
                                    "their positions on a smooth curve, turning the short way round. None: the view "
                                    "is left alone."}}},
        {"tracks", {{"type", "array"},
                    {"maxItems", world::k_max_cutscene_tracks},
                    {"items", {{"type", "object"},
                               {"additionalProperties", false},
                               {"required", {"entity", "keys"}},
                               {"properties",
                                {{"entity", id_schema("The placed entity it moves (one track each; commands call it `id`).")},
                                 {"keys", {{"type", "array"},
                                           {"minItems", 1},
                                           {"maxItems", world::k_max_cutscene_keys},
                                           {"items", entity_key},
                                           {"description", "In time order, each later than the one before."}}}}}}},
                    {"description", "Entities moved while it plays, in the view only (the scene keeps where they "
                                    "stand). 8192 keys in all at most."}}},
        {"clips", {{"type", "array"},
                   {"maxItems", world::k_max_cutscene_events},
                   {"items", {{"type", "object"},
                              {"additionalProperties", false},
                              {"required", {"t", "entity", "clip"}},
                              {"properties",
                               {{"t", time_schema()},
                                {"entity", id_schema("A skinned mesh entity (play_animation's `id`).")},
                                {"clip", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_clip_bytes}}},
                                {"blend_seconds", number(0, world::k_max_cutscene_blend, "Fading from what showed. Default 0.2.")},
                                {"loop", {{"type", "boolean"}, {"description", "Default true (as play_animation)."}}},
                                {"speed", number(-world::k_max_cutscene_clip_speed, world::k_max_cutscene_clip_speed,
                                                 "1 normal (the default), 2 twice as fast, negative backwards.")}}}}},
                   {"description", "Clips played as play_animation plays them, when time passes them."}}},
        {"sounds", {{"type", "array"},
                    {"maxItems", world::k_max_cutscene_events},
                    {"items", {{"type", "object"},
                               {"additionalProperties", false},
                               {"required", {"t", "sound"}},
                               {"properties",
                                {{"t", time_schema()},
                                 {"sound", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_sound_bytes},
                                            {"description", "A sound's name (get_audio lists them)."}}},
                                 {"entity", id_schema("Who says it (as speak, whose `id` it is: from its mouth, its lips "
                                                      "moving with a sound that has lip sync).")},
                                 {"at", point_schema("Where it is made (as play_sound), when no entity says it.")},
                                 {"loudness", number(0, world::k_max_cutscene_loudness, "Its level at 1 m. Default 1.")},
                                 {"rate", number(world::k_min_cutscene_sound_rate, world::k_max_cutscene_sound_rate,
                                                 "How fast it is played, as play_sound's and speak's (default: theirs: 1, or "
                                                 "a speaker's voice by its size).")}}}}},
                    {"description", "Sounds played when time passes them: each has an entity or at, not both."}}},
    };
}

// One in full, as set_cutscene takes it: track rotations as {pitch, yaw, roll} (as get_entity gives an entity's).
Json full_json(const Cutscene& c) {
    Json j = Json::parse(world::save_cutscene(c));
    for (usize i = 0; i < c.tracks.size(); ++i) {
        if (!c.tracks[i].turns) continue;
        for (usize k = 0; k < c.tracks[i].keys.size(); ++k) {
            const EulerDegrees r = euler_from_quat(c.tracks[i].keys[k].rotation);
            j["tracks"][i]["keys"][k]["rotation"] = {{"pitch", r.pitch}, {"yaw", r.yaw}, {"roll", r.roll}};
        }
    }
    return j;
}

// The entities it names that the scene does not have (deleted, or in a cell not loaded).
Json missing_entities(const EditorState& state, const Cutscene& c) {
    Json ids = Json::array();
    const auto add_id = [&](world::EntityId id) {
        if (id != 0 && state.scene.find(id) == nullptr && std::find(ids.begin(), ids.end(), Json(id)) == ids.end()) {
            ids.push_back(id);
        }
    };
    for (const world::EntityTrack& t : c.tracks) add_id(t.entity);
    const auto add_look = [&](const world::CameraLook& l) {
        if (l.kind == world::CameraLook::Kind::entity) add_id(l.entity);
    };
    add_look(c.look_at);
    for (const world::CameraKey& k : c.camera) add_look(k.look_at);
    for (const world::ClipEvent& e : c.clips) add_id(e.entity);
    for (const world::SoundEvent& e : c.sounds) add_id(e.entity);
    return ids;
}

Json summary_json(const EditorState& state, const Cutscene& c) {
    Json j = {{"name", c.name},
              {"seconds", c.seconds},
              {"end", world::to_string(c.end)},
              {"camera_keys", c.camera.size()},
              {"tracks", c.tracks.size()},
              {"clips", c.clips.size()},
              {"sounds", c.sounds.size()}};
    if (Json missing = missing_entities(state, c); !missing.empty()) j["missing"] = std::move(missing);
    return j;
}

Json state_json(const CutsceneState& s) {
    Json j = {{"playing", s.playing()}};
    const Cutscene& c = s.cutscene();
    if (c.name.empty()) return j;
    j["name"] = c.name;
    j["time"] = s.time();
    j["shown_time"] = s.shown_time();
    j["seconds"] = c.seconds;
    j["speed"] = s.speed();
    j["end"] = world::to_string(c.end);
    j["held"] = s.held();
    j["passes"] = s.passes();
    j["drives_camera"] = s.drives_camera();
    if (s.drives_camera()) {
        const world::CameraPose& p = s.camera_pose();
        j["camera"] = {{"position", {p.position.x, p.position.y, p.position.z}}, {"yaw", p.yaw_degrees}, {"pitch", p.pitch_degrees}};
        if (p.fov_degrees > 0.0f) j["camera"]["vertical_fov_degrees"] = p.fov_degrees;
        if (p.focus > 0.0f) {
            j["camera"]["focus"] = p.focus;
            j["camera"]["focus_blur"] = p.focus_blur;
        }
    }
    Json posed = Json::array();
    for (const world::EntityTrack& t : c.tracks) {
        if (s.poses().contains(t.entity)) posed.push_back(t.entity);
    }
    j["entities"] = std::move(posed);
    j["missing"] = s.missing();
    j["look_missing"] = s.look_missing();
    j["clips_fired"] = s.clips_fired();
    j["sounds_fired"] = s.sounds_fired();
    j["queued"] = s.fired().size();
    j["lock_player"] = s.lock_player(); // (both as played: also once it has ended)
    j["skippable"] = s.skippable_flag();
    j["camera_given_up"] = s.camera_given_up();
    j["failed"] = s.failed();
    j["dropped"] = s.dropped();
    if (!s.last_error().empty()) j["last_error"] = s.last_error();
    return j;
}

const Cutscene* find(const Cutscenes& list, const std::string& name) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const Cutscene& c) { return c.name == name; });
    return it == list.end() ? nullptr : &*it;
}
Cutscene* find(Cutscenes& list, const std::string& name) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const Cutscene& c) { return c.name == name; });
    return it == list.end() ? nullptr : &*it;
}

// Puts `c` in place of the one of its name (none: takes that one out), or
// adds it at `index` (where it was).
void put(Cutscenes& list, const std::string& name, const std::optional<Cutscene>& c, usize index) {
    const auto it = std::find_if(list.begin(), list.end(), [&](const Cutscene& o) { return o.name == name; });
    if (!c) {
        if (it != list.end()) list.erase(it);
    } else if (it != list.end()) {
        *it = *c;
    } else {
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(std::min(index, list.size())), *c);
    }
}

// The one playing follows an edit of it (made, undone or redone): its
// copy replaced at its time, or, gone, stopped and the view handed back.
void follow_edit(EditorState& state, const std::string& name) {
    ++state.cutscene_edits; // (the Timeline panel lays its rows out again)
    CutsceneState* playing = state.cutscenes;
    // An export taking this one's frames (the edits are refused then, not an undo or redo of
    // one): failed, said why, rather than its frames made two cutscenes'.
    CutsceneExport* exporter = state.cutscene_export;
    if (exporter != nullptr && exporter->taking_frames() && exporter->job().cutscene == name) {
        exporter->fail("the cutscene was changed while its frames were taken (an undo or redo of " + name + ")", playing);
        if (playing != nullptr) playing->apply_camera(state.camera); // (the view handed back)
    }
    if (playing == nullptr || !playing->playing() || playing->cutscene().name != name) return;
    if (const Cutscene* c = find(state.scene.cutscenes, name)) {
        playing->refresh(*c);
    } else {
        playing->cancel();
        playing->apply_camera(state.camera);
    }
}

// Records a change to one cutscene, before and after (none: not there). Only
// that one is kept (a list of large ones is not copied for every edit).
void record(EditorState& state, CommandContext& context, const std::string& name, usize index,
            std::optional<Cutscene> before, std::optional<Cutscene> after) {
    context.record(scene_change(
        state,
        [&state, name, index, b = std::move(before)] {
            put(state.scene.cutscenes, name, b, index);
            follow_edit(state, name);
        },
        [&state, name, index, a = std::move(after)] {
            put(state.scene.cutscenes, name, a, index);
            follow_edit(state, name);
        }));
}

// An open world with cells not loaded: entities not here may be in them.
bool may_be_elsewhere(const EditorState& state) {
    return state.world != nullptr && state.world->active(state.scene_generation) && !state.world->all_loaded();
}

// Puts `c` in place of the one of its name, or adds it: checked (itself,
// with `check_entities` every entity it names in the scene, the scene's
// count and totals), recorded for undo, and the one playing follows.
CommandResult commit(EditorState& state, CommandContext& context, Cutscene c, bool check_entities) {
    if (const auto bad = world::check_cutscene(c)) return CommandResult::failure(*bad);
    if (check_entities && !may_be_elsewhere(state)) {
        const Json missing = missing_entities(state, c);
        if (!missing.empty()) {
            return CommandResult::failure("entity " + missing[0].dump() +
                                          " is not in the scene (tracks, look_at, clips and sounds name placed entities)");
        }
    }
    Cutscenes& list = state.scene.cutscenes;
    Cutscene* existing = find(list, c.name);
    if (existing == nullptr && list.size() >= world::k_max_cutscenes) {
        return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_cutscenes) + " cutscenes");
    }
    // Within the scene's totals, with it in place of the one it replaces.
    usize keys = world::cutscene_keys(c), events = world::cutscene_events(c);
    for (const Cutscene& o : list) {
        if (o.name == c.name) continue;
        keys += world::cutscene_keys(o);
        events += world::cutscene_events(o);
    }
    if (keys > world::k_max_scene_cutscene_keys || events > world::k_max_scene_cutscene_events) {
        return CommandResult::failure("a scene's cutscenes have at most " + std::to_string(world::k_max_scene_cutscene_keys) +
                                      " keys and " + std::to_string(world::k_max_scene_cutscene_events) +
                                      " clips and sounds in all (this would make " + std::to_string(keys) + " and " +
                                      std::to_string(events) + ")");
    }
    std::optional<Cutscene> before;
    usize index = list.size();
    const bool created = existing == nullptr;
    if (existing != nullptr) {
        index = static_cast<usize>(existing - list.data());
        before = std::move(*existing);
        *existing = c;
    } else {
        list.push_back(c);
    }
    Json out = summary_json(state, c);
    out["created"] = created;
    const std::string name = c.name;
    record(state, context, name, index, std::move(before), std::move(c));
    follow_edit(state, name);
    return CommandResult::success(std::move(out));
}

using world::cutscene_key_at;

// Where a new key at `t` goes (keys in time order).
template <typename Key>
usize insert_at(const std::vector<Key>& keys, double t) {
    return static_cast<usize>(std::find_if(keys.begin(), keys.end(), [&](const Key& k) { return k.t > t; }) - keys.begin());
}

// {pitch, yaw, roll} degrees, or [x, y, z, w] (made unit); none: all zeros.
std::optional<Quat> rotation_from(const Json& j) {
    if (j.is_object()) {
        return normalize(quat_from_euler({j.value("pitch", 0.0f), j.value("yaw", 0.0f), j.value("roll", 0.0f)}));
    }
    double q[4] = {};
    double big = 0.0;
    for (usize i = 0; i < 4; ++i) {
        q[i] = j[i].get<double>();
        if (!std::isfinite(q[i])) return std::nullopt;
        big = std::max(big, std::fabs(q[i]));
    }
    if (!(big > 0.0)) return std::nullopt;
    double length = 0.0;
    for (double& v : q) {
        v /= big;
        length += v * v;
    }
    length = std::sqrt(length);
    return Quat{static_cast<float>(q[0] / length), static_cast<float>(q[1] / length), static_cast<float>(q[2] / length),
                static_cast<float>(q[3] / length)};
}

// A look_at as given (`key`: a camera key's, \"own\" too); none and `why` when it is not one.
std::optional<world::CameraLook> camera_look_from(const Json& l, bool key, std::string& why) {
    world::CameraLook look;
    if (l.is_null()) return look;
    if (l.is_array()) {
        look.kind = world::CameraLook::Kind::point;
        look.point = dvec3_from(l);
    } else if (l.is_object()) {
        look.kind = world::CameraLook::Kind::entity;
        look.entity = l["entity"].get<world::EntityId>();
        if (l.contains("offset")) look.offset = dvec3_from(l["offset"]);
    } else if (l.is_string()) {
        if (!key || l.get<std::string>() != "own") {
            why = key ? "the one word it takes is \"own\"" : "must be an entity's id, {entity, offset} or a point";
            return std::nullopt;
        }
        look.kind = world::CameraLook::Kind::own;
    } else {
        look.kind = world::CameraLook::Kind::entity;
        look.entity = l.get<world::EntityId>();
    }
    return look;
}

// What a camera key faces: its own look_at, or the cutscene's for a key without one (null: its yaw
// and pitch).
Json looks_at_json(const world::CameraKey& k, const world::CameraLook& cutscene_look) {
    if (k.look_at.aims()) return camera_look_args(k.look_at);
    if (k.look_at.kind == world::CameraLook::Kind::none && cutscene_look.aims()) return camera_look_args(cutscene_look);
    return nullptr;
}

// Where entities a camera key of `c` looks at are drawn now (the scene's, as the cutscene playing
// has them), its tracks at the time asked.
CutsceneLookTargets look_targets_for(const EditorState& state, const Cutscene& c) {
    const DrawnPoseMaps drawn = state.cutscenes != nullptr ? state.cutscenes->drawn_poses : DrawnPoseMaps{};
    return CutsceneLookTargets(state.scene, drawn, state.meshes, &c);
}

// set_cutscene_key's work (key_camera_here's too): one camera key, or one
// track key, put at `t` (the one there replaced, the fields given changed).
CommandResult set_key(EditorState& state, CommandContext& context, const Json& args) {
    const std::string name = args["name"].get<std::string>();
    const Cutscene* found = find(state.scene.cutscenes, name);
    if (found == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (set_cutscene makes one)");
    Cutscene c = *found;
    const double t = args["t"].get<double>();
    const bool on_track = args.contains("entity") || args.contains("track");
    if (args.contains("entity") && args.contains("track")) return CommandResult::failure("give entity or track, not both");
    std::optional<world::CutsceneEase> ease;
    if (args.contains("ease")) ease = world::cutscene_ease_from_string(args["ease"].get<std::string>());
    Json out;
    if (!on_track) {
        for (const char* no : {"rotation", "scale"}) {
            if (args.contains(no)) return CommandResult::failure(std::string(no) + " is for a track's key (give entity or track)");
        }
        // What it looks at: an entity (here, or maybe in a cell not loaded), a point, its own view, or
        // (null) none set.
        std::optional<world::CameraLook> look;
        if (args.contains("look_at")) {
            std::string why;
            look = camera_look_from(args["look_at"], true, why);
            if (!look) return CommandResult::failure("look_at: " + why);
            if (look->kind == world::CameraLook::Kind::entity && state.scene.find(look->entity) == nullptr && !may_be_elsewhere(state)) {
                return CommandResult::failure("look_at: entity " + std::to_string(look->entity) + " is not in the scene");
            }
        }
        std::vector<world::CameraKey>& keys = c.camera;
        const std::optional<usize> at = cutscene_key_at(keys, t);
        const CutsceneLookTargets targets = look_targets_for(state, c);
        world::CameraKey k;
        if (at) {
            k = keys[*at];
        } else if (!keys.empty()) {
            // A new key starts where the camera is at `t`, facing as it does there (what the keys round
            // it look at, where it is drawn), and looks at what the key before it does (fields not given).
            const world::CameraPose p = world::sample_camera(c, t, &targets);
            const usize before = insert_at(keys, t);
            k = {t, p.position, p.yaw_degrees, p.pitch_degrees, p.fov_degrees, world::CutsceneEase::linear,
                 before > 0 ? keys[before - 1].look_at : world::CameraLook{}, p.focus,
                 p.focus > 0.0f ? p.focus_blur : 0.5f};
        } else {
            if (!args.contains("position")) return CommandResult::failure("position is needed for the first camera key");
            k.t = t;
        }
        if (args.contains("position")) k.position = dvec3_from(args["position"]);
        k.yaw_degrees = args.value("yaw", k.yaw_degrees);
        k.pitch_degrees = args.value("pitch", k.pitch_degrees);
        k.fov_degrees = args.value("vertical_fov_degrees", k.fov_degrees);
        if (args.contains("focus")) {
            if (args["focus"].is_null()) {
                // Taken off: off every key (a shot has a focus on all its keys or none).
                if (args.contains("focus_blur")) return CommandResult::failure("focus_blur needs focus (focus is null: taken off)");
                for (world::CameraKey& o : keys) {
                    o.focus = 0.0f;
                    o.focus_blur = world::CameraKey{}.focus_blur;
                }
                k.focus = 0.0f;
                k.focus_blur = world::CameraKey{}.focus_blur;
            } else {
                k.focus = args["focus"].get<float>();
                // A shot that had no focus has this one on every key from now (pulled by setting others).
                if (!keys.empty() && keys[0].focus == 0.0f) {
                    if (!at) k.focus_blur = world::CameraKey{}.focus_blur;
                    const float blur = args.value("focus_blur", k.focus_blur);
                    for (world::CameraKey& o : keys) {
                        o.focus = k.focus;
                        o.focus_blur = blur;
                    }
                }
            }
        }
        if (args.contains("focus_blur")) {
            if (k.focus == 0.0f) return CommandResult::failure("focus_blur needs focus");
            k.focus_blur = args["focus_blur"].get<float>();
        }
        if (look && !(*look == k.look_at)) {
            // Its look set or taken off: the facing it gets (set) or had (taken off) kept as its own yaw
            // and pitch (those not given), so taking the look off later keeps the view.
            world::CameraKey facing = k;
            if (look->aims()) facing.look_at = *look;
            const auto [yaw, pitch] = world::camera_key_facing(facing, c.look_at, k.position, t, &targets);
            if (!args.contains("yaw")) k.yaw_degrees = static_cast<float>(std::remainder(static_cast<double>(yaw), 360.0));
            if (!args.contains("pitch")) k.pitch_degrees = std::clamp(pitch, -89.0f, 89.0f);
            k.look_at = *look;
        }
        if (ease) k.ease = *ease;
        const usize index = at ? *at : insert_at(keys, t);
        if (at) {
            keys[index] = k;
        } else {
            keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index), k);
        }
        out = {{"camera_key", index}, {"replaced", at.has_value()}, {"looks_at", looks_at_json(k, c.look_at)}};
    } else {
        for (const char* no : {"yaw", "pitch", "vertical_fov_degrees", "focus", "focus_blur", "look_at"}) {
            if (args.contains(no)) return CommandResult::failure(std::string(no) + " is for a camera key (leave out entity and track)");
        }
        world::EntityTrack* track = nullptr;
        if (args.contains("track")) {
            const usize i = args["track"].get<usize>();
            if (i >= c.tracks.size()) {
                return CommandResult::failure("the cutscene has " + std::to_string(c.tracks.size()) + " tracks (track counts from 0)");
            }
            track = &c.tracks[i];
        } else {
            const world::EntityId id = args["entity"].get<world::EntityId>();
            const auto it = std::find_if(c.tracks.begin(), c.tracks.end(), [&](const world::EntityTrack& o) { return o.entity == id; });
            if (it != c.tracks.end()) {
                track = &*it;
            } else {
                // A new track for it: it must be here (or may be, in a cell not loaded).
                if (state.scene.find(id) == nullptr && !may_be_elsewhere(state)) {
                    return CommandResult::failure("entity " + std::to_string(id) + " is not in the scene");
                }
                if (!args.contains("position")) return CommandResult::failure("position is needed for a new track's first key");
                c.tracks.push_back({id, false, false, {}});
                track = &c.tracks.back();
            }
        }
        // What the entity has of its own: what its keys show where the track keys none.
        world::TrackPose own;
        if (const world::Entity* e = state.scene.find(track->entity)) own = {e->transform.position, e->transform.rotation, e->transform.scale};
        std::vector<world::EntityKey>& keys = track->keys;
        const std::optional<usize> at = cutscene_key_at(keys, t);
        world::EntityKey k;
        if (at) {
            k = keys[*at];
        } else if (!keys.empty()) {
            world::TrackPose p = own;
            world::sample_track(*track, t, p);
            k = {t, p.position, p.rotation, p.scale, world::CutsceneEase::linear};
        } else {
            k = {t, own.position, own.rotation, own.scale, world::CutsceneEase::linear};
        }
        if (args.contains("position")) k.position = dvec3_from(args["position"]);
        if (args.contains("rotation")) {
            const std::optional<Quat> q = rotation_from(args["rotation"]);
            if (!q) return CommandResult::failure("rotation must not be all zeros");
            k.rotation = *q;
            // A track that did not turn turns from now: its other keys keep showing the entity's own.
            if (!track->turns) {
                for (world::EntityKey& o : keys) o.rotation = own.rotation;
                track->turns = true;
            }
        }
        if (args.contains("scale")) {
            k.scale = vec3_from(args["scale"]);
            if (!track->scales) {
                for (world::EntityKey& o : keys) o.scale = own.scale;
                track->scales = true;
            }
        }
        if (ease) k.ease = *ease;
        const usize index = at ? *at : insert_at(keys, t);
        if (at) {
            keys[index] = k;
        } else {
            keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index), k);
        }
        out = {{"track", static_cast<usize>(track - c.tracks.data())}, {"track_key", index}, {"replaced", at.has_value()}};
    }
    CommandResult r = commit(state, context, std::move(c), false);
    if (r.ok) r.value.update(out);
    return r;
}

// set_cutscene_key's (and remove_cutscene_key's) properties.
Json key_properties(bool removing) {
    Json p = {{"name", name_schema()},
              {"t", time_schema()},
              {"entity", id_schema(removing ? "The entity whose track's key it is (none, and no track: a camera key)."
                                            : "A track's key: the track of this entity (made if it has none). None, and no "
                                              "track: a camera key.")},
              {"track", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_cutscene_tracks - 1},
                         {"description", "A track's key: the track by its place in `tracks` (from 0)."}}}};
    if (removing) return p;
    p["position"] = point_schema("Where the camera or entity is, world metres. Needed for a first key; else left out "
                                 "keeps the key's (a new key: where the cutscene has it at t).");
    p["yaw"] = yaw_schema();
    p["pitch"] = pitch_schema();
    p["vertical_fov_degrees"] = fov_schema();
    p["focus"] = focus_schema();
    p["focus"]["type"] = {"number", "null"};
    p["focus"]["description"] = "A camera key's: how far away the picture is sharp, metres (see set_cutscene). On a "
                                "cutscene whose keys have none, every key gets it (then set others to pull it); null "
                                "takes the focus off every key.";
    p["focus_blur"] = focus_blur_schema();
    p["look_at"] = look_at_schema(true, true,
                                  "A camera key's: what it looks at, an entity's id (where it is drawn at that moment; it must "
                                  "be in the scene; aimed at the middle of a skinned character's body) or {entity, offset} "
                                  "(aimed that far from its position, world metres), or a point [x, y, z]; its yaw and pitch "
                                  "then unused. \"own\": its own yaw and pitch, not the cutscene's look_at. null takes it off "
                                  "(its yaw and pitch, or the cutscene's look_at). Set or taken off, the way it faces is kept as "
                                  "its yaw and pitch (unless given), so taking it off keeps the view. Left out: kept (a new key: "
                                  "the key before it's).");
    p["rotation"] = rotation_schema();
    p["scale"] = scale_schema();
    p["ease"] = ease_schema();
    return p;
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "cutscene command could not be registered");
}

// A command that edits a cutscene or moves the one playing: refused while an export takes its frames
// (it plays its cutscene at its own steps: an edit or a step would make them another cutscene's).
void add(ai::CommandRegistry& registry, EditorState& state, ai::CommandDesc desc) {
    desc.run = [&state, name = desc.name, run = std::move(desc.run)](const Json& args, CommandContext& context) {
        if (state.cutscene_export != nullptr && state.cutscene_export->taking_frames()) {
            return CommandResult::failure(name + " is refused while a cutscene export takes its frames (get_export_state; "
                                                 "cancel_export stops it)");
        }
        return run(args, context);
    };
    add(registry, std::move(desc));
}

CommandResult no_cutscenes() { return CommandResult::failure("cutscenes cannot be played here"); }

// The track `args` name by `track` (its place) or `entity` (none: the count of tracks).
usize track_named(const Cutscene& c, const Json& args) {
    if (args.contains("track")) return std::min(args["track"].get<usize>(), c.tracks.size());
    const world::EntityId id = args["entity"].get<world::EntityId>();
    for (usize j = 0; j < c.tracks.size(); ++j) {
        if (c.tracks[j].entity == id) return j;
    }
    return c.tracks.size();
}

// The event `args` name (`clip_event` or `sound_event`, its place from 0), checked; null and `why` when not.
struct EventNamed {
    bool clip = true;
    usize index = 0;
};
std::optional<EventNamed> event_named(const Cutscene& c, const Json& args, std::string& why) {
    if (args.contains("clip_event") == args.contains("sound_event")) {
        why = "give clip_event or sound_event (its place in that list, from 0), one of them";
        return std::nullopt;
    }
    EventNamed e{args.contains("clip_event"), args[args.contains("clip_event") ? "clip_event" : "sound_event"].get<usize>()};
    const usize count = e.clip ? c.clips.size() : c.sounds.size();
    if (e.index >= count) {
        why = "it has " + std::to_string(count) + (e.clip ? " clips" : " sounds") + " (counted from 0)";
        return std::nullopt;
    }
    return e;
}

// Moves events[from] to `to`, after those already at that time; its new place.
template <typename Event>
usize move_event(std::vector<Event>& events, usize from, double to) {
    Event e = std::move(events[from]);
    e.t = to;
    events.erase(events.begin() + static_cast<std::ptrdiff_t>(from));
    const auto at = std::upper_bound(events.begin(), events.end(), to, [](double v, const Event& o) { return v < o.t; });
    const usize index = static_cast<usize>(at - events.begin());
    events.insert(at, std::move(e));
    return index;
}

// Moves events[from] to place `index`, at `t` (an event move undone or redone: exactly where it was).
template <typename Event>
void place_event(std::vector<Event>& events, usize from, usize index, double t) {
    if (from >= events.size()) return;
    Event e = std::move(events[from]);
    e.t = t;
    events.erase(events.begin() + static_cast<std::ptrdiff_t>(from));
    events.insert(events.begin() + static_cast<std::ptrdiff_t>(std::min(index, events.size())), std::move(e));
}

// Moves the key at `t` (within world::k_cutscene_same_time) to `to`, back in time order: its new
// place, or why not.
template <typename Key>
std::optional<usize> move_key(std::vector<Key>& keys, double t, double to, std::string& why) {
    const std::optional<usize> at = cutscene_key_at(keys, t);
    if (!at) {
        why = "no key at that time (get_cutscenes lists them)";
        return std::nullopt;
    }
    if (cutscene_key_at(keys, to, *at)) {
        why = "a key is already at " + std::to_string(to) + " s (remove it first)";
        return std::nullopt;
    }
    Key k = keys[*at];
    k.t = to;
    keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(*at));
    const usize index = insert_at(keys, to);
    keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index), k);
    return index;
}

// The scene's cutscene `args` name, or the failure to return.
Cutscene* named(EditorState& state, const Json& args, CommandResult& failure) {
    const std::string name = args["name"].get<std::string>();
    Cutscene* found = find(state.scene.cutscenes, name);
    if (found == nullptr) failure = CommandResult::failure("the scene has no cutscene named \"" + name + "\" (get_cutscenes lists them)");
    return found;
}

// Records a small edit of the cutscene `name`, made already: `undo` and `redo` (each taking the
// cutscene, found again by its name) keep only what changed, not the cutscene (a step a few dozen
// bytes, where two copies of one at the caps are about 1.4 MB). Every step after it is undone
// first, so what they name (a key's time, an event's place) is where it was. The one playing
// follows the edit, its undo and its redo (follow_edit: EditorState::cutscene_edits counted).
template <typename Undo, typename Redo>
void record_small_edit(EditorState& state, CommandContext& context, const std::string& name, Undo undo, Redo redo) {
    context.record(scene_change(
        state,
        [&state, name, undo = std::move(undo)] {
            if (Cutscene* c = find(state.scene.cutscenes, name)) undo(*c);
            follow_edit(state, name);
        },
        [&state, name, redo = std::move(redo)] {
            if (Cutscene* c = find(state.scene.cutscenes, name)) redo(*c);
            follow_edit(state, name);
        }));
    follow_edit(state, name);
}

// The latest time a key or event of `c` lies at (0: none).
double latest_time(const Cutscene& c) {
    double t = 0.0;
    if (!c.camera.empty()) t = std::max(t, c.camera.back().t);
    for (const world::EntityTrack& track : c.tracks) {
        if (!track.keys.empty()) t = std::max(t, track.keys.back().t);
    }
    if (!c.clips.empty()) t = std::max(t, c.clips.back().t);
    if (!c.sounds.empty()) t = std::max(t, c.sounds.back().t);
    return t;
}

// add_cutscene_event's work: one clip or sound put in at `t`, after those already there, checked
// as set_cutscene checks it (and its entity in the scene), within the cutscene's and the scene's caps.
CommandResult add_event(EditorState& state, CommandContext& context, const Json& args) {
    CommandResult failure;
    Cutscene* c = named(state, args, failure);
    if (c == nullptr) return failure;
    const bool clip = args.contains("clip");
    if (clip == args.contains("sound")) return CommandResult::failure("give clip (a clip's name) or sound (a sound's name), one of them");
    // Checked as one event of a cutscene of its length (the same words set_cutscene's check uses).
    Cutscene probe;
    probe.name = c->name;
    probe.seconds = c->seconds;
    const double t = args["t"].get<double>();
    if (clip) {
        for (const char* no : {"at", "loudness", "rate"}) {
            if (args.contains(no)) return CommandResult::failure(std::string(no) + " is for a sound");
        }
        if (!args.contains("entity")) return CommandResult::failure("a clip needs the entity it plays on");
        world::ClipEvent e;
        e.t = t;
        e.entity = args["entity"].get<world::EntityId>();
        e.clip = args["clip"].get<std::string>();
        e.blend_seconds = args.value("blend_seconds", e.blend_seconds);
        e.loop = args.value("loop", e.loop);
        e.speed = args.value("speed", e.speed);
        probe.clips.push_back(std::move(e));
    } else {
        for (const char* no : {"blend_seconds", "loop", "speed"}) {
            if (args.contains(no)) return CommandResult::failure(std::string(no) + " is for a clip");
        }
        if (args.contains("entity") == args.contains("at")) return CommandResult::failure("a sound has an entity who says it or at, one of them");
        world::SoundEvent e;
        e.t = t;
        e.sound = args["sound"].get<std::string>();
        if (args.contains("entity")) e.entity = args["entity"].get<world::EntityId>();
        if (args.contains("at")) e.at = dvec3_from(args["at"]);
        e.loudness = args.value("loudness", e.loudness);
        e.rate = args.value("rate", e.rate);
        probe.sounds.push_back(std::move(e));
    }
    if (const auto bad = world::check_cutscene(probe)) return CommandResult::failure(*bad);
    if (!may_be_elsewhere(state)) {
        const Json missing = missing_entities(state, probe);
        if (!missing.empty()) return CommandResult::failure("entity " + missing[0].dump() + " is not in the scene");
    }
    if ((clip ? c->clips.size() : c->sounds.size()) >= world::k_max_cutscene_events) {
        return CommandResult::failure("a cutscene has at most " + std::to_string(world::k_max_cutscene_events) + (clip ? " clips" : " sounds"));
    }
    usize events = 0;
    for (const Cutscene& o : state.scene.cutscenes) events += world::cutscene_events(o);
    if (events >= world::k_max_scene_cutscene_events) {
        return CommandResult::failure("a scene's cutscenes have at most " + std::to_string(world::k_max_scene_cutscene_events) +
                                      " clips and sounds in all");
    }
    const std::string name = c->name;
    Json out;
    if (clip) {
        world::ClipEvent e = std::move(probe.clips[0]);
        const auto at = std::upper_bound(c->clips.begin(), c->clips.end(), t, [](double v, const world::ClipEvent& o) { return v < o.t; });
        const usize index = static_cast<usize>(at - c->clips.begin());
        c->clips.insert(at, e);
        record_small_edit(
            state, context, name, [index](Cutscene& o) { if (index < o.clips.size()) o.clips.erase(o.clips.begin() + static_cast<std::ptrdiff_t>(index)); },
            [index, e](Cutscene& o) { o.clips.insert(o.clips.begin() + static_cast<std::ptrdiff_t>(std::min(index, o.clips.size())), e); });
        out["clip_event"] = index;
    } else {
        world::SoundEvent e = std::move(probe.sounds[0]);
        const auto at = std::upper_bound(c->sounds.begin(), c->sounds.end(), t, [](double v, const world::SoundEvent& o) { return v < o.t; });
        const usize index = static_cast<usize>(at - c->sounds.begin());
        c->sounds.insert(at, e);
        record_small_edit(
            state, context, name, [index](Cutscene& o) { if (index < o.sounds.size()) o.sounds.erase(o.sounds.begin() + static_cast<std::ptrdiff_t>(index)); },
            [index, e](Cutscene& o) { o.sounds.insert(o.sounds.begin() + static_cast<std::ptrdiff_t>(std::min(index, o.sounds.size())), e); });
        out["sound_event"] = index;
    }
    CommandResult r = CommandResult::success(summary_json(state, *find(state.scene.cutscenes, name)));
    r.value.update(out);
    return r;
}

// What show_timeline reports: the cutscene shown, its playhead and preview, the panel's view.
Json timeline_view_json(const EditorState& state) {
    const TimelineView& v = state.timeline_view;
    const PanelSpec* panel = state.layout.find(k_timeline_panel);
    Json out = {{"open", panel != nullptr && panel->open},
                {"name", v.cutscene.empty() ? Json(nullptr) : Json(v.cutscene)},
                {"time", v.playhead},
                {"previewing", v.previewing && timeline_holds_preview(state)},
                {"shown", {v.shown_from, v.shown_to}}};
    if (const Cutscene* c = v.cutscene.empty() ? nullptr : find(state.scene.cutscenes, v.cutscene)) {
        out["seconds"] = c->seconds;
        out["counts"] = {{"camera_keys", c->camera.size()}, {"tracks", c->tracks.size()}, {"clips", c->clips.size()},
                         {"sounds", c->sounds.size()}};
    }
    const CutsceneState* s = state.cutscenes;
    out["playing"] = s != nullptr && s->playing() && s->cutscene().name == v.cutscene && !v.cutscene.empty();
    return out;
}

// show_timeline's arguments made real, every one checked before any is taken.
CommandResult show_timeline(const Json& args, EditorState& state) {
    TimelineView& view = state.timeline_view;
    if (args.empty()) return CommandResult::success(timeline_view_json(state));
    std::string name = view.cutscene;
    if (args.contains("name")) name = args["name"].get<std::string>();
    const Cutscene* c = name.empty() ? nullptr : find(state.scene.cutscenes, name);
    if (c == nullptr) {
        if (name.empty()) return CommandResult::failure("no cutscene is shown: give its name (get_cutscenes lists them)");
        return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (get_cutscenes lists them)");
    }
    double time = name == view.cutscene ? std::min(view.playhead, c->seconds) : 0.0;
    if (args.contains("time")) {
        time = args["time"].get<double>();
        if (time > c->seconds) {
            return CommandResult::failure("time must be from 0 to its seconds (" + std::to_string(c->seconds) + ")");
        }
    }
    const bool held = timeline_holds_preview(state);
    const bool preview = args.contains("preview") ? args["preview"].get<bool>() : view.previewing && held;
    if (preview && state.cutscenes == nullptr) return no_cutscenes();
    const bool moved = name != view.cutscene || time != view.playhead;
    if (preview && (!held || moved || !view.previewing)) {
        // Held at the playhead (as play_cutscene at speed 0): the view and its entities where it puts
        // them. A preview neither holds the player still nor is anything to skip.
        const std::string error = state.cutscenes->play(state.scene, name, time, 0.0f, false, false);
        if (!error.empty()) return CommandResult::failure(error); // (nothing changed: the view is set after)
        view.preview_serial = state.cutscenes->serial();
        state.cutscenes->apply_camera(state.camera);
    } else if (!preview && view.previewing && held) {
        state.cutscenes->cancel();
        state.cutscenes->apply_camera(state.camera);
    }
    view.cutscene = name;
    view.playhead = time;
    view.previewing = preview;
    (void)state.layout.show(k_timeline_panel);
    return CommandResult::success(timeline_view_json(state));
}

// Many markers at once (the timeline's multi-select): a camera key, a track's key, a clip or a sound,
// each by its place as get_cutscenes gives them.
struct MarkerNamed {
    enum class Kind : u8 { camera, track, clip, sound };
    Kind kind = Kind::camera;
    usize track = 0; // a track's key: the track's place
    usize index = 0; // its place among the camera's keys, the track's keys, the clips or the sounds
    auto operator<=>(const MarkerNamed&) const = default;
};

// The most markers one call names: every key and event a cutscene may hold.
constexpr usize k_max_markers_named =
    world::k_max_cutscene_keys + world::k_max_cutscene_track_keys + 2 * world::k_max_cutscene_events;

Json markers_schema(const char* description) {
    const auto place = [](usize most) { return Json{{"type", "integer"}, {"minimum", 0}, {"maximum", most - 1}}; };
    return {{"type", "array"},
            {"minItems", 1},
            {"maxItems", k_max_markers_named},
            {"items",
             {{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"camera_key", place(world::k_max_cutscene_keys)},
                {"track", place(world::k_max_cutscene_tracks)},
                {"track_key", place(world::k_max_cutscene_keys)},
                {"clip_event", place(world::k_max_cutscene_events)},
                {"sound_event", place(world::k_max_cutscene_events)}}}}},
            {"description", description}};
}

// The markers `list` names, checked, in order and each once; none and `why` when one is not there.
std::optional<std::vector<MarkerNamed>> markers_named(const Cutscene& c, const Json& list, std::string& why) {
    std::vector<MarkerNamed> out;
    out.reserve(list.size());
    for (usize i = 0; i < list.size(); ++i) {
        const Json& m = list[i];
        const std::string at = "markers[" + std::to_string(i) + "]: ";
        const int given = int{m.contains("camera_key")} + int{m.contains("track")} + int{m.contains("clip_event")} +
                          int{m.contains("sound_event")};
        if (given != 1 || m.contains("track") != m.contains("track_key")) {
            why = at + "give camera_key, track with track_key, clip_event or sound_event (one of them)";
            return std::nullopt;
        }
        MarkerNamed n;
        usize count = 0;
        if (m.contains("camera_key")) {
            n = {MarkerNamed::Kind::camera, 0, m["camera_key"].get<usize>()};
            count = c.camera.size();
        } else if (m.contains("track")) {
            n = {MarkerNamed::Kind::track, m["track"].get<usize>(), m["track_key"].get<usize>()};
            if (n.track >= c.tracks.size()) {
                why = at + "it has " + std::to_string(c.tracks.size()) + " tracks (counted from 0)";
                return std::nullopt;
            }
            count = c.tracks[n.track].keys.size();
        } else if (m.contains("clip_event")) {
            n = {MarkerNamed::Kind::clip, 0, m["clip_event"].get<usize>()};
            count = c.clips.size();
        } else {
            n = {MarkerNamed::Kind::sound, 0, m["sound_event"].get<usize>()};
            count = c.sounds.size();
        }
        if (n.index >= count) {
            why = at + "that row has " + std::to_string(count) + " (counted from 0; get_cutscenes lists them)";
            return std::nullopt;
        }
        out.push_back(n);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

Json marker_json(const MarkerNamed& m) {
    switch (m.kind) {
    case MarkerNamed::Kind::camera: return {{"camera_key", m.index}};
    case MarkerNamed::Kind::track: return {{"track", m.track}, {"track_key", m.index}};
    case MarkerNamed::Kind::clip: return {{"clip_event", m.index}};
    case MarkerNamed::Kind::sound: return {{"sound_event", m.index}};
    }
    return Json::object();
}

// The rows of `c` the markers lie on, each with which of its places are named.
struct MarkerRows {
    std::vector<bool> camera, clips, sounds;
    std::vector<std::vector<bool>> tracks;
};
MarkerRows marker_rows(const Cutscene& c, const std::vector<MarkerNamed>& markers) {
    MarkerRows r;
    r.camera.assign(c.camera.size(), false);
    r.clips.assign(c.clips.size(), false);
    r.sounds.assign(c.sounds.size(), false);
    r.tracks.resize(c.tracks.size());
    for (usize i = 0; i < c.tracks.size(); ++i) r.tracks[i].assign(c.tracks[i].keys.size(), false);
    for (const MarkerNamed& m : markers) {
        switch (m.kind) {
        case MarkerNamed::Kind::camera: r.camera[m.index] = true; break;
        case MarkerNamed::Kind::track: r.tracks[m.track][m.index] = true; break;
        case MarkerNamed::Kind::clip: r.clips[m.index] = true; break;
        case MarkerNamed::Kind::sound: r.sounds[m.index] = true; break;
        }
    }
    return r;
}

// Those of `list` named in `named` taken out.
template <typename T>
void take_named(std::vector<T>& list, const std::vector<bool>& named) {
    usize kept = 0;
    for (usize i = 0; i < list.size(); ++i) {
        if (named[i]) continue;
        if (kept != i) list[kept] = std::move(list[i]); // (never onto itself: a self-move empties it)
        ++kept;
    }
    list.resize(kept);
}

// A time shifted that went a hair outside 0 to `seconds` (sums of doubles) put back on the edge;
// false when it is truly outside.
bool within_length(double& t, double seconds) {
    if (t < 0.0) {
        if (t < -world::k_cutscene_same_time) return false;
        t = 0.0;
    }
    if (t > seconds) {
        if (t > seconds + world::k_cutscene_same_time) return false;
        t = seconds;
    }
    return true;
}

// Those of `list` named in `named` moved `by` seconds and put back in time order (equal times: in
// the order they were); where each named one went, in order of its old place, into `places`.
template <typename T>
void shift_named(std::vector<T>& list, const std::vector<bool>& named, double by, double seconds, std::vector<usize>& places) {
    std::vector<usize> order(list.size());
    for (usize i = 0; i < list.size(); ++i) {
        order[i] = i;
        if (!named[i]) continue;
        double to = list[i].t + by;
        (void)within_length(to, seconds); // (checked before: only a hair past an edge is put back on it)
        list[i].t = to;
    }
    // (At equal times the ones moved go after those already there, as move_cutscene_event puts one;
    // among either, in the order they were.)
    std::stable_sort(order.begin(), order.end(), [&](usize a, usize b) {
        if (list[a].t != list[b].t) return list[a].t < list[b].t;
        return !named[a] && named[b];
    });
    std::vector<T> sorted;
    sorted.reserve(list.size());
    std::vector<usize> went(list.size());
    for (usize i = 0; i < order.size(); ++i) {
        went[order[i]] = i;
        sorted.push_back(std::move(list[order[i]]));
    }
    list = std::move(sorted);
    places.clear();
    for (usize i = 0; i < named.size(); ++i) {
        if (named[i]) places.push_back(went[i]);
    }
}

// Two keys of a row at one time (within world::k_cutscene_same_time): the first such time, if any.
// `moved` (their places after the move; empty: any pair counts).
template <typename Key>
std::optional<double> keys_clash(const std::vector<Key>& keys, const std::vector<usize>& moved = {}) {
    std::vector<bool> is_moved(keys.size(), moved.empty());
    for (const usize i : moved) is_moved[i] = true;
    for (usize i = 1; i < keys.size(); ++i) {
        if ((is_moved[i] || is_moved[i - 1]) && keys[i].t - keys[i - 1].t <= world::k_cutscene_same_time) return keys[i].t;
    }
    return std::nullopt;
}

// edit_cutscene_markers' work: the markers named moved by `shift` seconds or taken out, one undo step.
CommandResult edit_markers(EditorState& state, CommandContext& context, const Json& args) {
    CommandResult failure;
    const Cutscene* found = named(state, args, failure);
    if (found == nullptr) return failure;
    const bool remove = args.value("remove", false);
    if (remove == args.contains("shift")) return CommandResult::failure("give shift (seconds) or remove: true, one of them");
    std::string why;
    const std::optional<std::vector<MarkerNamed>> markers = markers_named(*found, args["markers"], why);
    if (!markers) return CommandResult::failure(why);
    Cutscene c = *found;
    const MarkerRows rows = marker_rows(c, *markers);
    Json out = Json::object();
    if (remove) {
        take_named(c.camera, rows.camera);
        take_named(c.clips, rows.clips);
        take_named(c.sounds, rows.sounds);
        Json gone = Json::array();
        for (usize i = c.tracks.size(); i-- > 0;) {
            take_named(c.tracks[i].keys, rows.tracks[i]);
            if (c.tracks[i].keys.empty()) {
                gone.push_back(c.tracks[i].entity);
                c.tracks.erase(c.tracks.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        out["removed"] = markers->size();
        out["tracks_removed"] = std::move(gone); // (their entities: a track left with no keys goes)
    } else {
        const double by = args["shift"].get<double>();
        if (std::fabs(by) <= world::k_cutscene_same_time) return CommandResult::failure("shift is 0 (nothing to move)");
        for (const MarkerNamed& m : *markers) {
            double t = 0.0;
            switch (m.kind) {
            case MarkerNamed::Kind::camera: t = c.camera[m.index].t; break;
            case MarkerNamed::Kind::track: t = c.tracks[m.track].keys[m.index].t; break;
            case MarkerNamed::Kind::clip: t = c.clips[m.index].t; break;
            case MarkerNamed::Kind::sound: t = c.sounds[m.index].t; break;
            }
            double to = t + by;
            if (!within_length(to, c.seconds)) {
                return CommandResult::failure("the marker at " + std::to_string(t) + " s would go to " + std::to_string(t + by) +
                                              " s, outside 0 to its seconds (" + std::to_string(c.seconds) + ")");
            }
        }
        std::vector<usize> camera, clips, sounds;
        std::vector<std::vector<usize>> tracks(c.tracks.size());
        shift_named(c.camera, rows.camera, by, c.seconds, camera);
        shift_named(c.clips, rows.clips, by, c.seconds, clips);
        shift_named(c.sounds, rows.sounds, by, c.seconds, sounds);
        for (usize i = 0; i < c.tracks.size(); ++i) shift_named(c.tracks[i].keys, rows.tracks[i], by, c.seconds, tracks[i]);
        if (const std::optional<double> t = keys_clash(c.camera, camera); t && !camera.empty()) {
            return CommandResult::failure("camera: two keys would be at " + std::to_string(*t) + " s (a key not moved is there)");
        }
        for (usize i = 0; i < c.tracks.size(); ++i) {
            if (const std::optional<double> t = keys_clash(c.tracks[i].keys, tracks[i]); t && !tracks[i].empty()) {
                return CommandResult::failure("track " + std::to_string(i) + ": two keys would be at " + std::to_string(*t) +
                                              " s (a key not moved is there)");
            }
        }
        // Where they went, in the order named (sorted, each once), as markers name them.
        Json places = Json::array();
        usize ci = 0, cl = 0, so = 0;
        std::vector<usize> ti(c.tracks.size(), 0);
        for (const MarkerNamed& m : *markers) {
            MarkerNamed to = m;
            switch (m.kind) {
            case MarkerNamed::Kind::camera: to.index = camera[ci++]; break;
            case MarkerNamed::Kind::track: to.index = tracks[m.track][ti[m.track]++]; break;
            case MarkerNamed::Kind::clip: to.index = clips[cl++]; break;
            case MarkerNamed::Kind::sound: to.index = sounds[so++]; break;
            }
            places.push_back(marker_json(to));
        }
        out["markers"] = std::move(places);
    }
    CommandResult r = commit(state, context, std::move(c), false);
    if (r.ok) r.value.update(out);
    return r;
}

// copy_cutscene_markers' work: the markers named as a cutscene of their own (set_cutscene's text),
// their times from the earliest of them.
CommandResult copy_markers(const EditorState& state, const Json& args) {
    const std::string name = args["name"].get<std::string>();
    const Cutscene* c = find(state.scene.cutscenes, name);
    if (c == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (get_cutscenes lists them)");
    std::string why;
    const std::optional<std::vector<MarkerNamed>> markers = markers_named(*c, args["markers"], why);
    if (!markers) return CommandResult::failure(why);
    Cutscene copied;
    copied.name = "copied";
    copied.look_at = {};
    double from = c->seconds, to = 0.0;
    std::vector<i64> track_of(c->tracks.size(), -1);
    for (const MarkerNamed& m : *markers) {
        switch (m.kind) {
        case MarkerNamed::Kind::camera: {
            world::CameraKey k = c->camera[m.index];
            // (A key with no look of its own looks as its cutscene does: copied, it keeps that look.)
            if (k.look_at.kind == world::CameraLook::Kind::none) k.look_at = c->look_at;
            copied.camera.push_back(k);
            break;
        }
        case MarkerNamed::Kind::track: {
            const world::EntityTrack& t = c->tracks[m.track];
            if (track_of[m.track] < 0) {
                track_of[m.track] = static_cast<i64>(copied.tracks.size());
                copied.tracks.push_back({t.entity, t.turns, t.scales, {}});
            }
            copied.tracks[static_cast<usize>(track_of[m.track])].keys.push_back(t.keys[m.index]);
            break;
        }
        case MarkerNamed::Kind::clip: copied.clips.push_back(c->clips[m.index]); break;
        case MarkerNamed::Kind::sound: copied.sounds.push_back(c->sounds[m.index]); break;
        }
    }
    const auto span = [&](const auto& list) {
        for (const auto& o : list) {
            from = std::min(from, o.t);
            to = std::max(to, o.t);
        }
    };
    span(copied.camera);
    span(copied.clips);
    span(copied.sounds);
    for (const world::EntityTrack& t : copied.tracks) span(t.keys);
    const auto shift = [&](auto& list) {
        for (auto& o : list) o.t = std::max(0.0, o.t - from);
    };
    shift(copied.camera);
    shift(copied.clips);
    shift(copied.sounds);
    for (world::EntityTrack& t : copied.tracks) shift(t.keys);
    copied.seconds = std::max(to - from, world::k_min_cutscene_seconds);
    Json out = {{"copied", full_json(copied)}, {"from", from}, {"seconds", copied.seconds}, {"count", markers->size()}};
    return CommandResult::success(std::move(out));
}

// Puts `k` into `keys` (in time order), in place of one at its time.
template <typename Key>
void put_key(std::vector<Key>& keys, const Key& k) {
    if (const std::optional<usize> at = cutscene_key_at(keys, k.t)) {
        keys[*at] = k;
    } else {
        keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(insert_at(keys, k.t)), k);
    }
}

// Puts `e` after the events already at its time; its place.
template <typename Event>
usize put_event(std::vector<Event>& events, Event e) {
    const auto at = std::upper_bound(events.begin(), events.end(), e.t, [](double v, const Event& o) { return v < o.t; });
    const usize index = static_cast<usize>(at - events.begin());
    events.insert(at, std::move(e));
    return index;
}

// paste_cutscene_markers' work: what copy_cutscene_markers gave put in at `at` seconds, one undo step.
CommandResult paste_markers(EditorState& state, CommandContext& context, const Json& args) {
    CommandResult failure;
    const Cutscene* found = named(state, args, failure);
    if (found == nullptr) return failure;
    Cutscene copied;
    if (const auto bad = world::load_cutscene(args["markers"].dump(), copied)) {
        return CommandResult::failure("markers: " + bad->message + " (give what copy_cutscene_markers returned as `copied`)");
    }
    if (args.contains("entity")) {
        if (copied.tracks.size() > 1) {
            return CommandResult::failure("entity puts one track's keys onto another entity; these hold " +
                                          std::to_string(copied.tracks.size()) + " tracks");
        }
        const world::EntityId id = args["entity"].get<world::EntityId>();
        for (world::EntityTrack& t : copied.tracks) t.entity = id;
        for (world::ClipEvent& e : copied.clips) e.entity = id;
        for (world::SoundEvent& e : copied.sounds) {
            if (e.entity != 0) e.entity = id;
        }
    }
    Cutscene c = *found;
    const double at = args["at"].get<double>();
    double last = 0.0;
    const auto latest = [&](const auto& list) {
        for (const auto& o : list) last = std::max(last, o.t);
    };
    latest(copied.camera);
    latest(copied.clips);
    latest(copied.sounds);
    for (const world::EntityTrack& t : copied.tracks) latest(t.keys);
    double end = at + last;
    if (!within_length(end, c.seconds)) {
        return CommandResult::failure("they span " + std::to_string(last) + " s: put in at " + std::to_string(at) +
                                      " s they would end past its seconds (" + std::to_string(c.seconds) + ")");
    }
    const auto when = [&](double t) { return std::min(at + t, c.seconds); };
    // Two copied keys of a row that would land at one time (within a microsecond) would be one: refused.
    const auto landing_clash = [&](const auto& keys) {
        for (usize i = 1; i < keys.size(); ++i) {
            if (when(keys[i].t) - when(keys[i - 1].t) <= world::k_cutscene_same_time) return true;
        }
        return false;
    };
    bool clash = landing_clash(copied.camera);
    for (const world::EntityTrack& t : copied.tracks) clash = clash || landing_clash(t.keys);
    if (clash) return CommandResult::failure("two copied keys of one row would land at one time (within a microsecond)");
    for (world::CameraKey k : copied.camera) {
        k.t = when(k.t);
        put_key(c.camera, k);
    }
    for (const world::EntityTrack& from : copied.tracks) {
        auto it = std::find_if(c.tracks.begin(), c.tracks.end(), [&](const world::EntityTrack& o) { return o.entity == from.entity; });
        if (it == c.tracks.end()) {
            if (c.tracks.size() >= world::k_max_cutscene_tracks) {
                return CommandResult::failure("a cutscene has at most " + std::to_string(world::k_max_cutscene_tracks) + " tracks");
            }
            c.tracks.push_back({from.entity, from.turns, from.scales, {}});
            it = c.tracks.end() - 1;
        }
        world::EntityTrack& into = *it;
        // Rotation and scale are keyed on every key or none: a side that keys none shows the entity's own.
        world::TrackPose own;
        if (const world::Entity* e = state.scene.find(into.entity)) own = {e->transform.position, e->transform.rotation, e->transform.scale};
        // What the track shows at a time before the paste (a key there, else sampled between its keys):
        // a pasted key that keys no rotation or scale takes the track's, so the entity does not jump.
        const world::EntityTrack was = into;
        const auto shown_at = [&](double t) {
            if (const std::optional<usize> k = cutscene_key_at(was.keys, t)) {
                return world::TrackPose{was.keys[*k].position, was.keys[*k].rotation, was.keys[*k].scale};
            }
            world::TrackPose p = own;
            if (!was.keys.empty()) world::sample_track(was, t, p);
            return p;
        };
        if (from.turns && !into.turns) {
            for (world::EntityKey& o : into.keys) o.rotation = own.rotation;
            into.turns = true;
        }
        if (from.scales && !into.scales) {
            for (world::EntityKey& o : into.keys) o.scale = own.scale;
            into.scales = true;
        }
        for (world::EntityKey k : from.keys) {
            k.t = when(k.t);
            if (into.turns && !from.turns) k.rotation = was.turns ? shown_at(k.t).rotation : own.rotation;
            if (into.scales && !from.scales) k.scale = was.scales ? shown_at(k.t).scale : own.scale;
            put_key(into.keys, k);
        }
    }
    for (world::ClipEvent e : copied.clips) {
        e.t = when(e.t);
        (void)put_event(c.clips, std::move(e));
    }
    for (world::SoundEvent e : copied.sounds) {
        e.t = when(e.t);
        (void)put_event(c.sounds, std::move(e));
    }
    // Where they went (each found again by its time; events: the last at their time, after those
    // already there).
    Json places = Json::array();
    for (const world::CameraKey& k : copied.camera) {
        if (const auto i = cutscene_key_at(c.camera, when(k.t))) places.push_back({{"camera_key", *i}});
    }
    for (const world::EntityTrack& from : copied.tracks) {
        const auto it = std::find_if(c.tracks.begin(), c.tracks.end(), [&](const world::EntityTrack& o) { return o.entity == from.entity; });
        const usize track = static_cast<usize>(it - c.tracks.begin());
        for (const world::EntityKey& k : from.keys) {
            if (const auto i = cutscene_key_at(it->keys, when(k.t))) places.push_back({{"track", track}, {"track_key", *i}});
        }
    }
    const auto event_places = [&](const auto& pasted, const auto& events, const char* key) {
        // The pasted ones are the last at each of their times, in the order pasted.
        for (usize p = 0; p < pasted.size(); ++p) {
            const double t = when(pasted[p].t);
            const auto end_at = std::upper_bound(events.begin(), events.end(), t, [](double v, const auto& o) { return v < o.t; });
            usize same_after = 0; // pasted ones at this time after this one
            for (usize q = p + 1; q < pasted.size(); ++q) {
                if (when(pasted[q].t) != t) break; // (copied in time order)
                ++same_after;
            }
            places.push_back({{key, static_cast<usize>(end_at - events.begin()) - 1 - same_after}});
        }
    };
    event_places(copied.clips, c.clips, "clip_event");
    event_places(copied.sounds, c.sounds, "sound_event");
    CommandResult r = commit(state, context, std::move(c), true);
    if (r.ok) r.value["markers"] = std::move(places);
    return r;
}

} // namespace

void lay_shot_focus(render::RenderSettings& settings, const world::CameraPose& pose) {
    if (!(pose.focus > 0.0f) || !std::isfinite(pose.focus) || !std::isfinite(pose.focus_blur)) return;
    const float focus = std::clamp(pose.focus, world::k_min_cutscene_focus, world::k_max_cutscene_focus);
    settings.depth_of_field = true;
    settings.dof_focus = focus;
    // (As a lens's: what is sharp either side of the focus grows with how far off it is.)
    settings.dof_range = world::k_cutscene_focus_band * focus;
    settings.dof_falloff = world::k_cutscene_focus_falloff * focus;
    // (Focused far off, a lens is sharp nearly everywhere: the blur fades past k_cutscene_focus_far.)
    settings.dof_blur = std::clamp(pose.focus_blur, 0.0f, 1.0f) * std::min(1.0f, world::k_cutscene_focus_far / focus);
}

void register_cutscene_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry, state,
        {"set_cutscene",
         "Makes a cutscene, or replaces the one of its name whole: `seconds` long (0.01 to 600), its `camera` keys "
         "(`yaw`, `pitch` and `vertical_fov_degrees` as set_camera's, the field of view on every key or none; "
         "`focus`, metres, and `focus_blur` give the shot depth of field, pulled from key to key, on every key or "
         "none; the "
         "view runs through their positions on a centripetal Catmull-Rom curve, turning the short way round; a "
         "key's `look_at`, an entity's id or a point [x, y, z], faces it from wherever the camera is instead of "
         "its yaw and pitch, following an entity as it is drawn (tracked or grown; {entity, offset} aims that far "
         "from it, else a skinned character's middle); the cutscene's own `look_at` is that of keys without one "
         "(\"own\" on a key keeps its yaw and pitch)), "
         "`tracks` moving placed entities (position, and rotation, {pitch, yaw, roll} as set_entity's, and scale "
         "on every key or none), `clips` played on skinned entities (as play_animation: `loop` default true, "
         "`speed`) and `sounds` spoken by an entity or made at a point (as speak and play_sound: `loudness`, "
         "`rate`), at their times, and what happens at its `end` (stop, hold, loop). Events and tracks name "
         "their entity `entity` (the commands they stand for call it `id`). Keys are in time order, each later "
         "than the one before; events are put in time order. Every entity it names must be in the "
         "scene (in an open world with cells not loaded, those not here are kept and skipped while missing). "
         "At most 64 cutscenes; 1024 keys a track, 64 tracks and 8192 track keys in all, 1024 clips and 1024 "
         "sounds a cutscene; 65536 keys and 16384 clips and sounds in all the scene's cutscenes. Saved with the "
         "scene or the world. Undoable. The one playing is replaced at its time. To change a key or two, "
         "set_cutscene_key, remove_cutscene_key and key_camera_here send and keep less.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "seconds"}},
              {"properties", cutscene_properties()}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Cutscene c;
             if (const auto bad = world::load_cutscene(args.dump(), c)) return CommandResult::failure(bad->message);
             return commit(state, context, std::move(c), true);
         }});

    add(registry, state,
        {"remove_cutscene",
         "Removes one of the scene's cutscenes (by name); the one playing stops. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema()}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             Cutscenes& list = state.scene.cutscenes;
             Cutscene* c = find(list, name);
             if (c == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\"");
             const usize index = static_cast<usize>(c - list.data());
             std::optional<Cutscene> before = std::move(*c);
             list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
             record(state, context, name, index, std::move(before), std::nullopt);
             follow_edit(state, name);
             return CommandResult::success({{"removed", name}});
         }});

    add(registry,
        {"get_cutscenes",
         "Lists the scene's cutscenes (`name`, `seconds`, `end`, how many `camera_keys`, `tracks`, `clips` and "
         "`sounds`, and the entities they name (tracks, look_at, events) that the scene does not have, `missing`), or with `name` that one "
         "in full as set_cutscene takes it (`cutscene`: track rotations as {pitch, yaw, roll}) and its `missing` "
         "entities.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"name", name_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 const std::string name = args["name"].get<std::string>();
                 Cutscene* c = find(state.scene.cutscenes, name);
                 if (c == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\"");
                 return CommandResult::success({{"cutscene", full_json(*c)}, {"missing", missing_entities(state, *c)}});
             }
             Json list = Json::array();
             for (const Cutscene& c : state.scene.cutscenes) list.push_back(summary_json(state, c));
             return CommandResult::success({{"cutscenes", std::move(list)}});
         }});

    add(registry, state,
        {"set_cutscene_key",
         "Puts one key into a cutscene at `t` seconds, replacing the one there (within a microsecond): a camera "
         "key (`position`, `yaw`, `pitch`, `vertical_fov_degrees`, `focus` (given to every key of a cutscene that "
         "had none; null takes it off them all), `focus_blur`, `ease`, `look_at`: an entity's id, {entity, "
         "offset}, a point, \"own\", or null to take it off; set or taken off, the way it faces is kept as its yaw "
         "and pitch), or with `entity` (its track, made if "
         "it has none) or `track` (its place in `tracks`) a track's key (`position`, `rotation` {pitch, yaw, "
         "roll} or [x, y, z, w], `scale`, `ease`). Fields left out keep the replaced key's; a new key's start "
         "where the cutscene has the camera or entity at `t` (a first key needs `position`). Giving `rotation` "
         "or `scale` to a track without them keys them on all its keys (the others keep the entity's own). The "
         "field of view is on every camera key or none. Undoable (that cutscene alone kept). The one playing "
         "follows at its time. Returns the cutscene's counts and `camera_key` (and `looks_at`: what it faces, its "
         "own or the cutscene's; null: its yaw and pitch), or `track` and `track_key`: the key's place, and "
         "`replaced`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name", "t"}}, {"properties", key_properties(false)}},
         false,
         [&state](const Json& args, CommandContext& context) { return set_key(state, context, args); }});

    add(registry, state,
        {"remove_cutscene_key",
         "Takes the key at `t` seconds (within a microsecond) out of a cutscene: a camera key, or with `entity` "
         "or `track` that track's (a track left with no keys goes: `track_removed`). Undoable (that cutscene "
         "alone kept). The one playing follows at its time.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name", "t"}}, {"properties", key_properties(true)}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const Cutscene* found = find(state.scene.cutscenes, name);
             if (found == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\"");
             if (args.contains("entity") && args.contains("track")) return CommandResult::failure("give entity or track, not both");
             Cutscene c = *found;
             const double t = args["t"].get<double>();
             bool track_removed = false;
             if (!args.contains("entity") && !args.contains("track")) {
                 const std::optional<usize> at = cutscene_key_at(c.camera, t);
                 if (!at) return CommandResult::failure("it has no camera key at that time (get_cutscenes lists them)");
                 c.camera.erase(c.camera.begin() + static_cast<std::ptrdiff_t>(*at));
             } else {
                 const usize i = track_named(c, args);
                 if (i >= c.tracks.size()) return CommandResult::failure("it has no such track");
                 std::vector<world::EntityKey>& keys = c.tracks[i].keys;
                 const std::optional<usize> at = cutscene_key_at(keys, t);
                 if (!at) return CommandResult::failure("that track has no key at that time (get_cutscenes lists them)");
                 keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(*at));
                 if (keys.empty()) {
                     c.tracks.erase(c.tracks.begin() + static_cast<std::ptrdiff_t>(i));
                     track_removed = true;
                 }
             }
             CommandResult r = commit(state, context, std::move(c), false);
             if (r.ok) r.value["track_removed"] = track_removed;
             return r;
         }});

    add(registry, state,
        {"move_cutscene_key",
         "Moves the key at `t` seconds (within a microsecond) to `to` seconds, keeping all it holds: a camera "
         "key, or with `entity` or `track` that track's; put back in time order. Refused onto another key of "
         "the same camera or track, past the cutscene's end, or onto its own time (nothing to move). One undo "
         "step keeping only the times (a key dragged on the timeline is one). The one playing follows at its "
         "time. Returns the counts and `camera_key` or `track` and `track_key`: its new place.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "t", "to"}},
              {"properties", [] {
                   Json p = key_properties(true);
                   p["to"] = number(0, world::k_max_cutscene_seconds, "Where it goes: seconds from the start, within its seconds.");
                   return p;
               }()}},
         false,
         [&state](const Json& args, CommandContext& context) {
             CommandResult failure;
             Cutscene* c = named(state, args, failure);
             if (c == nullptr) return failure;
             if (args.contains("entity") && args.contains("track")) return CommandResult::failure("give entity or track, not both");
             const double t = args["t"].get<double>(), to = args["to"].get<double>();
             if (to > c->seconds) return CommandResult::failure("to must be within its seconds (" + std::to_string(c->seconds) + ")");
             const bool camera = !args.contains("entity") && !args.contains("track");
             const usize track = camera ? 0 : track_named(*c, args);
             if (!camera && track >= c->tracks.size()) return CommandResult::failure("it has no such track");
             std::string why;
             const auto move_one = [&](auto& keys) -> std::optional<std::pair<usize, double>> {
                 const std::optional<usize> at = cutscene_key_at(keys, t);
                 if (at && std::fabs(keys[*at].t - to) <= world::k_cutscene_same_time) {
                     why = "it is at " + std::to_string(to) + " s already (nothing to move)";
                     return std::nullopt;
                 }
                 const double was = at ? keys[*at].t : t;
                 const std::optional<usize> index = move_key(keys, t, to, why);
                 if (!index) return std::nullopt;
                 return std::pair{*index, was};
             };
             const auto moved = camera ? move_one(c->camera) : move_one(c->tracks[track].keys);
             if (!moved) return CommandResult::failure((camera ? std::string("camera: ") : "track " + std::to_string(track) + ": ") + why);
             const double from = moved->second;
             // (Undone: the key at `to` back to exactly where it was; redone: there to `to`.)
             const auto shift = [camera, track](double a, double b) {
                 return [camera, track, a, b](Cutscene& o) {
                     std::string ignored;
                     if (camera) {
                         (void)move_key(o.camera, a, b, ignored);
                     } else if (track < o.tracks.size()) {
                         (void)move_key(o.tracks[track].keys, a, b, ignored);
                     }
                 };
             };
             const std::string name = c->name;
             record_small_edit(state, context, name, shift(to, from), shift(from, to));
             CommandResult r = CommandResult::success(summary_json(state, *find(state.scene.cutscenes, name)));
             if (camera) {
                 r.value["camera_key"] = moved->first;
             } else {
                 r.value["track"] = track;
                 r.value["track_key"] = moved->first;
             }
             return r;
         }});

    const Json event_place = {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_cutscene_events - 1}};
    add(registry, state,
        {"move_cutscene_event",
         "Moves one of a cutscene's events to `to` seconds: `clip_event` or `sound_event`, its place in the "
         "clips or the sounds (from 0, in time order, as get_cutscenes gives them); it goes after those already "
         "at that time. Refused onto its own time (nothing to move). One undo step keeping only its places and "
         "times; the one playing follows at its time. Returns the counts and `clip_event` or `sound_event`: "
         "its new place.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "to"}},
              {"properties",
               {{"name", name_schema()},
                {"clip_event", event_place},
                {"sound_event", event_place},
                {"to", number(0, world::k_max_cutscene_seconds, "Where it goes: seconds from the start, within its seconds.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             CommandResult failure;
             Cutscene* c = named(state, args, failure);
             if (c == nullptr) return failure;
             std::string why;
             const std::optional<EventNamed> e = event_named(*c, args, why);
             if (!e) return CommandResult::failure(why);
             const double to = args["to"].get<double>();
             if (to > c->seconds) return CommandResult::failure("to must be within its seconds (" + std::to_string(c->seconds) + ")");
             const usize from = e->index;
             const double was = e->clip ? c->clips[from].t : c->sounds[from].t;
             if (std::fabs(was - to) <= world::k_cutscene_same_time) {
                 return CommandResult::failure("it is at " + std::to_string(to) + " s already (nothing to move)");
             }
             const usize index = e->clip ? move_event(c->clips, from, to) : move_event(c->sounds, from, to);
             const bool clip = e->clip;
             const auto place = [clip](usize a, usize b, double t) {
                 return [clip, a, b, t](Cutscene& o) {
                     if (clip) {
                         place_event(o.clips, a, b, t);
                     } else {
                         place_event(o.sounds, a, b, t);
                     }
                 };
             };
             const std::string name = c->name;
             record_small_edit(state, context, name, place(index, from, was), place(from, index, to));
             CommandResult r = CommandResult::success(summary_json(state, *find(state.scene.cutscenes, name)));
             r.value[clip ? "clip_event" : "sound_event"] = index;
             return r;
         }});

    add(registry, state,
        {"remove_cutscene_event",
         "Takes one of a cutscene's events out: `clip_event` or `sound_event`, its place in the clips or the "
         "sounds (from 0, as get_cutscenes gives them). One undo step keeping only that event; the one playing "
         "follows.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema()}, {"clip_event", event_place}, {"sound_event", event_place}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             CommandResult failure;
             Cutscene* c = named(state, args, failure);
             if (c == nullptr) return failure;
             std::string why;
             const std::optional<EventNamed> e = event_named(*c, args, why);
             if (!e) return CommandResult::failure(why);
             const usize index = e->index;
             const std::string name = c->name;
             // (Undone: put back in its place; redone: taken out again.)
             const auto take_out = [index](auto& events) {
                 if (index < events.size()) events.erase(events.begin() + static_cast<std::ptrdiff_t>(index));
             };
             const auto put_back = [index](auto& events, const auto& event) {
                 events.insert(events.begin() + static_cast<std::ptrdiff_t>(std::min(index, events.size())), event);
             };
             if (e->clip) {
                 world::ClipEvent event = std::move(c->clips[index]);
                 take_out(c->clips);
                 record_small_edit(
                     state, context, name, [put_back, event](Cutscene& o) { put_back(o.clips, event); },
                     [take_out](Cutscene& o) { take_out(o.clips); });
             } else {
                 world::SoundEvent event = std::move(c->sounds[index]);
                 take_out(c->sounds);
                 record_small_edit(
                     state, context, name, [put_back, event](Cutscene& o) { put_back(o.sounds, event); },
                     [take_out](Cutscene& o) { take_out(o.sounds); });
             }
             return CommandResult::success(summary_json(state, *find(state.scene.cutscenes, name)));
         }});

    add(registry, state,
        {"add_cutscene_event",
         "Puts one event into a cutscene at `t` seconds, after those already at that time: a `clip` (its name; "
         "played on `entity`, a skinned mesh entity, as play_animation: `blend_seconds` default 0.2, `loop` "
         "default true, `speed` default 1) or a `sound` (its name, get_audio lists them; said by `entity` as "
         "speak, or made `at` a point as play_sound, one of them; `loudness` default 1, `rate`), as "
         "set_cutscene's clips and sounds. Its entity must be in the scene. One undo step keeping only that "
         "event; the one playing follows at its time (an event before its time does not fire). Returns "
         "the counts and `clip_event` or `sound_event`: its place.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "t"}},
              {"properties",
               {{"name", name_schema()},
                {"t", time_schema()},
                {"clip", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_clip_bytes},
                          {"description", "A clip's name (on the entity's skinned mesh)."}}},
                {"sound", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_sound_bytes},
                           {"description", "A sound's name (get_audio lists them)."}}},
                {"entity", id_schema("A clip's skinned entity, or who says a sound.")},
                {"at", point_schema("Where a sound is made, when no entity says it.")},
                {"blend_seconds", number(0, world::k_max_cutscene_blend, "A clip's fade from what showed. Default 0.2.")},
                {"loop", {{"type", "boolean"}, {"description", "A clip goes round. Default true."}}},
                {"speed", number(-world::k_max_cutscene_clip_speed, world::k_max_cutscene_clip_speed, "A clip's speed. Default 1.")},
                {"loudness", number(0, world::k_max_cutscene_loudness, "A sound's level at 1 m. Default 1.")},
                {"rate", number(world::k_min_cutscene_sound_rate, world::k_max_cutscene_sound_rate,
                                "How fast a sound is played (default: the command's own).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) { return add_event(state, context, args); }});

    add(registry, state,
        {"change_cutscene",
         "Changes a cutscene's length (`seconds`, 0.01 to 600: refused while a key or event lies past it), what "
         "happens at its `end` (stop, hold, loop) or what camera keys without their own look at (`look_at`: an "
         "entity's id, {entity, offset}, a point [x, y, z], or null for none) without sending it whole; give any. "
         "One undo step keeping only those (none when nothing changes: `changed` false). The one playing follows "
         "at its time. Returns the counts and `changed`.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"seconds", number(world::k_min_cutscene_seconds, world::k_max_cutscene_seconds, "Its length.")},
                {"end", {{"enum", {"stop", "hold", "loop"}}}},
                {"look_at", look_at_schema(false, true, "What camera keys without their own look_at look at (null: none, "
                                                        "their yaw and pitch).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             CommandResult failure;
             Cutscene* c = named(state, args, failure);
             if (c == nullptr) return failure;
             if (!args.contains("seconds") && !args.contains("end") && !args.contains("look_at")) {
                 return CommandResult::failure("give seconds, end or look_at (nothing to change)");
             }
             const double seconds = args.value("seconds", c->seconds);
             const world::CutsceneEnd end = args.contains("end") ? *world::cutscene_end_from_string(args["end"].get<std::string>()) : c->end;
             world::CameraLook look = c->look_at;
             if (args.contains("look_at")) {
                 std::string why;
                 const std::optional<world::CameraLook> given = camera_look_from(args["look_at"], false, why);
                 if (!given) return CommandResult::failure("look_at: " + why);
                 look = *given;
                 if (look.kind == world::CameraLook::Kind::entity && state.scene.find(look.entity) == nullptr && !may_be_elsewhere(state)) {
                     return CommandResult::failure("look_at: entity " + std::to_string(look.entity) + " is not in the scene");
                 }
                 Cutscene probe;
                 probe.name = c->name;
                 probe.seconds = c->seconds;
                 probe.look_at = look;
                 if (const auto bad = world::check_cutscene(probe)) return CommandResult::failure(*bad);
             }
             if (const double latest = latest_time(*c); latest > seconds) {
                 return CommandResult::failure("a key or event lies at " + std::to_string(latest) + " s, past " + std::to_string(seconds) +
                                               " (move or remove it first)");
             }
             const bool changed = seconds != c->seconds || end != c->end || !(look == c->look_at);
             const std::string name = c->name;
             if (changed) {
                 const double was_seconds = c->seconds;
                 const world::CutsceneEnd was_end = c->end;
                 const world::CameraLook was_look = c->look_at;
                 c->seconds = seconds;
                 c->end = end;
                 c->look_at = look;
                 const auto set = [](double s, world::CutsceneEnd e, const world::CameraLook& l) {
                     return [s, e, l](Cutscene& o) {
                         o.seconds = s;
                         o.end = e;
                         o.look_at = l;
                     };
                 };
                 record_small_edit(state, context, name, set(was_seconds, was_end, was_look), set(seconds, end, look));
             }
             CommandResult r = CommandResult::success(summary_json(state, *find(state.scene.cutscenes, name)));
             r.value["changed"] = changed;
             return r;
         }});

    add(registry, state,
        {"key_camera_here",
         "Puts a camera key into a cutscene at `t` seconds from where the camera is now (its position, yaw and "
         "pitch; its field of view when the cutscene's camera keys have one, or `fov` is true on the first), "
         "replacing the one there, as set_cutscene_key: the view as seen is what the key keeps, so its look_at is "
         "taken off (\"own\" when the cutscene's look_at would still turn it) unless `keep_look`. Undoable (that "
         "cutscene alone kept). Returns `camera_key`, `replaced` and `looks_at` (what the key faces; null: its "
         "yaw and pitch).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "t"}},
              {"properties",
               {{"name", name_schema()},
                {"t", time_schema()},
                {"ease", ease_schema()},
                {"fov", {{"type", "boolean"},
                         {"description", "Key the field of view too (default: as the cutscene's other camera keys)."}}},
                {"keep_look", {{"type", "boolean"},
                               {"description", "Keep the key's look_at (or, a new key, the one before it's). Default "
                                               "false: the key looks the way the camera does."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const Cutscene* found = find(state.scene.cutscenes, name);
             if (found == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (set_cutscene makes one)");
             const EditorCamera& cam = state.camera;
             const double reach = world::k_max_cutscene_reach;
             Json key = args;
             key.erase("fov");
             key.erase("keep_look");
             // (The view as seen: no look_at turning it, the cutscene's neither, unless asked to keep it.)
             if (!args.value("keep_look", false)) key["look_at"] = found->look_at.aims() ? Json("own") : Json(nullptr);
             key["position"] = {std::clamp(cam.position.x, -reach, reach), std::clamp(cam.position.y, -reach, reach),
                                std::clamp(cam.position.z, -reach, reach)};
             key["yaw"] = std::isfinite(cam.yaw_degrees) ? std::remainder(cam.yaw_degrees, 360.0f) : 0.0f;
             key["pitch"] = std::isfinite(cam.pitch_degrees) ? std::clamp(cam.pitch_degrees, -89.0f, 89.0f) : 0.0f;
             const bool keyed_fov = !found->camera.empty() && found->camera[0].fov_degrees > 0.0f;
             if (args.value("fov", keyed_fov)) {
                 const float fov = std::isfinite(cam.vertical_fov_degrees) ? cam.vertical_fov_degrees : 60.0f;
                 key["vertical_fov_degrees"] = std::clamp(fov, world::k_min_cutscene_fov, world::k_max_cutscene_fov);
             }
             return set_key(state, context, key);
         }});

    add(registry,
        {"play_cutscene",
         "Plays one of the scene's cutscenes in the view, from `from` seconds (default 0; events before it do "
         "not fire) at `speed` (0 to 16, default 1; 0 holds it at `from`). While it plays its camera keys drive "
         "the view (the editor's camera, or play's eyes) and hand it back at its end, each part (position, "
         "look, field of view) unless something else set it since (one held at speed 0 gives the editor's "
         "camera up to the person who flies it, until it is played again); its tracks move their "
         "entities in the view only (not saved, not on the undo history; back where the scene has them when it "
         "ends); its clips and sounds are played once each as time passes them (as play_animation, speak and "
         "play_sound, from the next frame, 32 a frame at most, the rest after), also when a long frame jumps over "
         "them. In play, while it drives the view, `lock_player` (default true) keeps the player's keys and mouse "
         "from moving them, and a `skippable` one (default true) is ended by Esc (or a key bound to "
         "stop_cutscene with `skip`): as stop_cutscene, so events not yet reached never fire. Time moves with "
         "the game's frames (a menu over play holds it). One plays at a time: another replaces it (events of "
         "the one before still waiting are dropped). View state, not undoable. Returns get_cutscene_state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"from", number(0, world::k_max_cutscene_seconds, "Seconds in to start at. Default 0.")},
                {"speed", number(0, CutsceneState::k_max_speed, "Times as fast. Default 1.")},
                {"lock_player", {{"type", "boolean"}, {"description", "In play, the player held still while it drives the view. Default true."}}},
                {"skippable", {{"type", "boolean"}, {"description", "Esc (or stop_cutscene with skip) ends it. Default true."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             const std::string error =
                 state.cutscenes->play(state.scene, args["name"].get<std::string>(), args.value("from", 0.0),
                                       args.value("speed", 1.0f), args.value("lock_player", true), args.value("skippable", true));
             if (!error.empty()) return CommandResult::failure(error);
             state.cutscenes->apply_camera(state.camera);
             return CommandResult::success(state_json(*state.cutscenes));
         }});

    add(registry,
        {"stop_cutscene",
         "Stops the cutscene playing now: the view is handed back (each part unless something else set it "
         "since), its entities are back where the scene has them, and its events not yet run are dropped. With "
         "`skip` only one that is skippable stops (for a key bound to skip). Returns `stopped` (its name, or "
         "null when none stopped).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"skip", {{"type", "boolean"}, {"description", "Only a skippable one (play_cutscene's skippable). Default false."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             CutsceneState& s = *state.cutscenes;
             Json stopped = nullptr;
             if (s.playing() && (!args.value("skip", false) || s.skippable())) {
                 stopped = s.cutscene().name;
                 s.cancel();
             }
             s.apply_camera(state.camera);
             return CommandResult::success({{"stopped", stopped}});
         }});

    add(registry, state,
        {"step_cutscene",
         "Moves the cutscene playing on by exactly `seconds` now (0 to 600; not times its speed): the view and "
         "its entities where that time puts them, the events passed fired (played from the next frame, 32 a frame at most). For "
         "frames made one by one at a fixed step. View state, not undoable. Returns get_cutscene_state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"seconds"}},
              {"properties", {{"seconds", number(0, world::k_max_cutscene_seconds, "Seconds to move on.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             if (!state.cutscenes->playing()) return CommandResult::failure("no cutscene is playing (play_cutscene)");
             state.cutscenes->advance(state.scene, args["seconds"].get<double>());
             state.cutscenes->apply_camera(state.camera);
             return CommandResult::success(state_json(*state.cutscenes));
         }});

    add(registry,
        {"show_timeline",
         "Opens the Timeline panel on one of the scene's cutscenes (`name`; default: the one shown) with its playhead "
         "at `time` seconds (default: where it was, or 0 for another cutscene). With `preview` true the cutscene is "
         "held there in the view (as play_cutscene at speed 0: the camera and its entities where that time puts "
         "them, no events fired), and moves with the playhead after; false ends such a preview (the view handed "
         "back). A preview is ended too when the panel is closed or another scene is loaded. With no arguments it "
         "changes nothing and reports: `open`, `name` (null: none), `time` (the playhead), `seconds`, `counts` of "
         "its keys and events, `previewing`, `playing` (that cutscene plays now) and `shown` (the seconds across "
         "the panel's width as last drawn; [0, 0] before). View state: not undoable. Nothing changes if any "
         "argument is refused.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema()},
                {"time", number(0, world::k_max_cutscene_seconds, "Where the playhead goes: seconds from its start, within its seconds.")},
                {"preview", {{"type", "boolean"}, {"description", "Hold the cutscene at the playhead in the view (true) or stop holding it (false)."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) { return show_timeline(args, state); }});

    add(registry,
        {"get_cutscene_state",
         "The cutscene playing (or last played): `playing`, `name`, `time` and `seconds`, `shown_time` (where its "
         "view and entities are posed: `time`, but while frames step half a loop or more they stay where they "
         "were shown; `step_cutscene` shows exactly the time), `speed`, `end`, `held` (at its end, held), `passes` (times a loop went round), `drives_camera` and the `camera` it "
         "puts the view at, the `entities` its tracks move now and how many tracks are `missing` their entity, "
         "`look_missing` (a camera key in use looks at an entity not there: its own yaw and pitch used), "
         "the `clips_fired` and `sounds_fired` since it started, those `queued` to run (32 a frame), `failed` "
         "(their command refused: `last_error` says why) and `dropped` (past the queue's cap, or still queued "
         "when it was stopped, replaced or edited, or another scene was loaded), `lock_player` and `skippable` "
         "(as played, also once it has ended) and `camera_given_up` (held, the person flew the editor camera: its entities still posed, the camera theirs "
         "until it is played again).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             return CommandResult::success(state_json(*state.cutscenes));
         }});

    add(registry, state,
        {"edit_cutscene_markers",
         "Moves many of a cutscene's markers by `shift` seconds together, or takes them out (`remove`: true): "
         "camera keys, tracks' keys, clips and sounds, each named in `markers` by its place as get_cutscenes "
         "gives them ({camera_key}, {track, track_key}, {clip_event} or {sound_event}). Moved, they stay in time "
         "order (refused where one would leave 0 to its seconds, or a key would land on a key of its row not "
         "moved); taken out, a track left with no keys goes (`tracks_removed`: their entities). One undo step "
         "(the cutscene kept whole); the one playing follows. Returns the counts and, moved, `markers`: their "
         "new places in the order named (sorted, each once).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "markers"}},
              {"properties",
               {{"name", name_schema()},
                {"markers", markers_schema("The markers, each by its place (as get_cutscenes gives them); one named twice counts once.")},
                {"shift", number(-world::k_max_cutscene_seconds, world::k_max_cutscene_seconds,
                                 "Seconds to move them all by (negative: earlier).")},
                {"remove", {{"type", "boolean"}, {"description", "True: take them out (instead of shift)."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) { return edit_markers(state, context, args); }});

    add(registry,
        {"copy_cutscene_markers",
         "Copies some of a cutscene's markers (camera keys, tracks' keys, clips, sounds; named as "
         "edit_cutscene_markers names them) as text: `copied`, a cutscene of their own as set_cutscene takes it, "
         "its times from the earliest of them (`from` in the cutscene it came from, `seconds` from first to "
         "last). Give `copied` to paste_cutscene_markers to put them in again, in this cutscene or another. "
         "Changes nothing.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "markers"}},
              {"properties", {{"name", name_schema()}, {"markers", markers_schema("The markers to copy, each by its place.")}}}},
         true,
         [&state](const Json& args, CommandContext&) { return copy_markers(state, args); }});

    add(registry, state,
        {"paste_cutscene_markers",
         "Puts copied markers (copy_cutscene_markers' `copied`) into a cutscene at `at` seconds: each at `at` "
         "plus its copied time. A key lands in place of one at its time; a track's keys go to the track of its "
         "entity (made if it has none) or, with `entity`, all onto that entity (one track copied); clips and "
         "sounds go after those at their time. Refused when the last would land past its seconds, or past the "
         "caps; their entities must be in the scene. One undo step (the cutscene kept whole); the one playing "
         "follows. Returns the counts and `markers`: their places, as edit_cutscene_markers names them.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "at", "markers"}},
              {"properties",
               {{"name", name_schema()},
                {"at", time_schema()},
                {"markers", {{"type", "object"}, {"description", "What copy_cutscene_markers returned as `copied`."}}},
                {"entity", id_schema("All the keys and events copied go onto this entity (one track copied at most).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) { return paste_markers(state, context, args); }});

    register_export_commands(registry, state);
}

} // namespace giant::editor
