// Cutscene commands (timeline piece 1): cutscenes made, replaced and
// removed (scene data, saved with the scene and the world's world.json,
// undoable), and played in the view (not undoable, as play_sound is).
#include "cutscene_state.h"
#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/world/cutscene.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>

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
                               {"ease", ease_schema()}}}};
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
    }
    Json posed = Json::array();
    for (const world::EntityTrack& t : c.tracks) {
        if (s.poses().contains(t.entity)) posed.push_back(t.entity);
    }
    j["entities"] = std::move(posed);
    j["missing"] = s.missing();
    j["clips_fired"] = s.clips_fired();
    j["sounds_fired"] = s.sounds_fired();
    j["queued"] = s.fired().size();
    j["lock_player"] = s.lock_player();
    j["skippable"] = s.skippable();
    j["failed"] = s.failed();
    j["dropped"] = s.dropped();
    if (!s.last_error().empty()) j["last_error"] = s.last_error();
    return j;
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
    CutsceneState* playing = state.cutscenes;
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
                                          " is not in the scene (tracks, clips and sounds name placed entities)");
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

constexpr double k_same_time = 1e-6; // seconds: a key this near `t` is the one at `t`

// The key at `t` (within k_same_time), if any.
template <typename Key>
std::optional<usize> key_at(const std::vector<Key>& keys, double t) {
    for (usize i = 0; i < keys.size(); ++i) {
        if (std::fabs(keys[i].t - t) <= k_same_time) return i;
    }
    return std::nullopt;
}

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
        std::vector<world::CameraKey>& keys = c.camera;
        const std::optional<usize> at = key_at(keys, t);
        world::CameraKey k;
        if (at) {
            k = keys[*at];
        } else if (!keys.empty()) {
            // A new key starts where the camera is at `t` (fields not given).
            const world::CameraPose p = world::sample_camera(keys, t);
            k = {t, p.position, p.yaw_degrees, p.pitch_degrees, p.fov_degrees, world::CutsceneEase::linear};
        } else {
            if (!args.contains("position")) return CommandResult::failure("position is needed for the first camera key");
            k.t = t;
        }
        if (args.contains("position")) k.position = dvec3_from(args["position"]);
        k.yaw_degrees = args.value("yaw", k.yaw_degrees);
        k.pitch_degrees = args.value("pitch", k.pitch_degrees);
        k.fov_degrees = args.value("vertical_fov_degrees", k.fov_degrees);
        if (ease) k.ease = *ease;
        const usize index = at ? *at : insert_at(keys, t);
        if (at) {
            keys[index] = k;
        } else {
            keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index), k);
        }
        out = {{"camera_key", index}, {"replaced", at.has_value()}};
    } else {
        for (const char* no : {"yaw", "pitch", "vertical_fov_degrees"}) {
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
        const std::optional<usize> at = key_at(keys, t);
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
    p["rotation"] = rotation_schema();
    p["scale"] = scale_schema();
    p["ease"] = ease_schema();
    return p;
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "cutscene command could not be registered");
}

CommandResult no_cutscenes() { return CommandResult::failure("cutscenes cannot be played here"); }

} // namespace

void register_cutscene_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_cutscene",
         "Makes a cutscene, or replaces the one of its name whole: `seconds` long (0.01 to 600), its `camera` keys "
         "(`yaw`, `pitch` and `vertical_fov_degrees` as set_camera's, the field of view on every key or none; the "
         "view runs through their positions on a centripetal Catmull-Rom curve, turning the short way round), "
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

    add(registry,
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
         "`sounds`, and the entities they name that the scene does not have, `missing`), or with `name` that one "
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

    add(registry,
        {"set_cutscene_key",
         "Puts one key into a cutscene at `t` seconds, replacing the one there (within a microsecond): a camera "
         "key (`position`, `yaw`, `pitch`, `vertical_fov_degrees`, `ease`), or with `entity` (its track, made if "
         "it has none) or `track` (its place in `tracks`) a track's key (`position`, `rotation` {pitch, yaw, "
         "roll} or [x, y, z, w], `scale`, `ease`). Fields left out keep the replaced key's; a new key's start "
         "where the cutscene has the camera or entity at `t` (a first key needs `position`). Giving `rotation` "
         "or `scale` to a track without them keys them on all its keys (the others keep the entity's own). The "
         "field of view is on every camera key or none. Undoable (that cutscene alone kept). The one playing "
         "follows at its time. Returns the cutscene's counts and `camera_key`, or `track` and `track_key`: the "
         "key's place, and `replaced`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name", "t"}}, {"properties", key_properties(false)}},
         false,
         [&state](const Json& args, CommandContext& context) { return set_key(state, context, args); }});

    add(registry,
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
                 const std::optional<usize> at = key_at(c.camera, t);
                 if (!at) return CommandResult::failure("it has no camera key at that time (get_cutscenes lists them)");
                 c.camera.erase(c.camera.begin() + static_cast<std::ptrdiff_t>(*at));
             } else {
                 usize i = c.tracks.size();
                 if (args.contains("track")) {
                     i = args["track"].get<usize>();
                 } else {
                     const world::EntityId id = args["entity"].get<world::EntityId>();
                     for (usize j = 0; j < c.tracks.size(); ++j) {
                         if (c.tracks[j].entity == id) i = j;
                     }
                 }
                 if (i >= c.tracks.size()) return CommandResult::failure("it has no such track");
                 std::vector<world::EntityKey>& keys = c.tracks[i].keys;
                 const std::optional<usize> at = key_at(keys, t);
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

    add(registry,
        {"key_camera_here",
         "Puts a camera key into a cutscene at `t` seconds from where the camera is now (its position, yaw and "
         "pitch; its field of view when the cutscene's camera keys have one, or `fov` is true on the first), "
         "replacing the one there, as set_cutscene_key. Undoable (that cutscene alone kept).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "t"}},
              {"properties",
               {{"name", name_schema()},
                {"t", time_schema()},
                {"ease", ease_schema()},
                {"fov", {{"type", "boolean"},
                         {"description", "Key the field of view too (default: as the cutscene's other camera keys)."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             const Cutscene* found = find(state.scene.cutscenes, name);
             if (found == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\" (set_cutscene makes one)");
             const EditorCamera& cam = state.camera;
             const double reach = world::k_max_cutscene_reach;
             Json key = args;
             key.erase("fov");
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
         "look, field of view) unless something else set it since; its tracks move their "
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

    add(registry,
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
        {"get_cutscene_state",
         "The cutscene playing (or last played): `playing`, `name`, `time` and `seconds`, `speed`, `end`, "
         "`held` (at its end, held), `passes` (times a loop went round), `drives_camera` and the `camera` it "
         "puts the view at, the `entities` its tracks move now and how many tracks are `missing` their entity, "
         "the `clips_fired` and `sounds_fired` since it started, those `queued` to run (32 a frame), `failed` "
         "(their command refused: `last_error` says why) and `dropped` (past the queue's cap, or still queued "
         "when it was stopped, replaced or edited, or another scene was loaded), `lock_player` and `skippable`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             return CommandResult::success(state_json(*state.cutscenes));
         }});
}

} // namespace giant::editor
