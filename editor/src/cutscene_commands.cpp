// Cutscene commands (timeline piece 1): cutscenes made, replaced and
// removed (scene data, saved with the scene and the world's world.json,
// undoable), and played in the view (not undoable, as play_sound is).
#include "cutscene_state.h"
#include "editor_commands.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/world/cutscene.h"

#include <algorithm>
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

Json cutscene_properties() {
    const Json camera_key = {
        {"type", "object"},
        {"additionalProperties", false},
        {"required", {"t", "position"}},
        {"properties",
         {{"t", time_schema()},
          {"position", point_schema("Where the camera is, world metres [x, y, z].")},
          {"yaw_degrees", number(-360, 360, "Which way it looks, as set_camera's yaw: 0 down -Z, 90 to -X. Default 0.")},
          {"pitch_degrees", number(-89, 89, "Up is positive. Default 0.")},
          {"fov_degrees", number(world::k_min_cutscene_fov, world::k_max_cutscene_fov,
                                 "Vertical field of view, on every key or none (none: the view's own).")},
          {"ease", ease_schema()}}}};
    const Json entity_key = {
        {"type", "object"},
        {"additionalProperties", false},
        {"required", {"t", "position"}},
        {"properties",
         {{"t", time_schema()},
          {"position", point_schema("Where the entity stands, world metres.")},
          {"rotation", {{"type", "array"},
                        {"items", {{"type", "number"}}},
                        {"minItems", 4},
                        {"maxItems", 4},
                        {"description", "A quaternion [x, y, z, w], as entities keep theirs; on every key of the "
                                        "track or none (none: its own)."}}},
          {"scale", {{"type", "array"},
                     {"items", {{"type", "number"}, {"minimum", 0.0001}, {"maximum", 1e6}}},
                     {"minItems", 3},
                     {"maxItems", 3},
                     {"description", "On every key of the track or none (none: its own)."}}},
          {"ease", ease_schema()}}}};
    return {
        {"name", name_schema()},
        {"seconds", number(0, world::k_max_cutscene_seconds, "Its length, over 0.")},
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
                                {{"entity", id_schema("The placed entity it moves (one track each).")},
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
                                {"entity", id_schema("A skinned mesh entity.")},
                                {"clip", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_cutscene_clip_bytes}}},
                                {"blend_seconds", number(0, world::k_max_cutscene_blend, "Fading from what showed. Default 0.2.")},
                                {"loop", {{"type", "boolean"}, {"description", "Default false."}}}}}}},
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
                                 {"entity", id_schema("Who says it (as speak: from its mouth, its lips moving with a "
                                                      "sound that has lip sync).")},
                                 {"at", point_schema("Where it is made (as play_sound), when no entity says it.")},
                                 {"loudness", number(0, world::k_max_cutscene_loudness, "Its level at 1 m. Default 1.")}}}}},
                    {"description", "Sounds played when time passes them: each has an entity or at, not both."}}},
    };
}

Json full_json(const Cutscene& c) { return Json::parse(world::save_cutscene(c)); }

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
        j["camera"] = {{"position", {p.position.x, p.position.y, p.position.z}},
                       {"yaw_degrees", p.yaw_degrees},
                       {"pitch_degrees", p.pitch_degrees}};
        if (p.fov_degrees > 0.0f) j["camera"]["fov_degrees"] = p.fov_degrees;
    }
    Json posed = Json::array();
    for (const world::EntityTrack& t : c.tracks) {
        if (s.poses().contains(t.entity)) posed.push_back(t.entity);
    }
    j["entities"] = std::move(posed);
    j["missing"] = s.missing();
    j["clips_fired"] = s.clips_fired();
    j["sounds_fired"] = s.sounds_fired();
    j["waiting"] = s.fired().size();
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

// Records a change to one cutscene, before and after (none: not there). Only
// that one is kept (a list of large ones is not copied for every edit).
void record(EditorState& state, CommandContext& context, const std::string& name, usize index,
            std::optional<Cutscene> before, std::optional<Cutscene> after) {
    context.record(scene_change(
        state, [&state, name, index, b = std::move(before)] { put(state.scene.cutscenes, name, b, index); },
        [&state, name, index, a = std::move(after)] { put(state.scene.cutscenes, name, a, index); }));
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
         "Makes a cutscene, or replaces the one of its name whole: `seconds` long, its `camera` keys (the view "
         "runs through their positions on a centripetal Catmull-Rom curve, turning the short way round; "
         "`fov_degrees` on every key or none), `tracks` moving placed entities (position, and rotation and scale "
         "on every key or none), `clips` played on skinned entities and `sounds` spoken by an entity or made at "
         "a point, at their times, and what happens at its `end` (stop, hold, loop). Keys are in time order, "
         "each later than the one before; events are put in time order. Every entity it names must be in the "
         "scene (in an open world with cells not loaded, those not here are kept and skipped while missing). "
         "At most 64 cutscenes; 1024 keys a track, 64 tracks and 8192 track keys in all, 1024 clips and 1024 "
         "sounds a cutscene; 600 seconds; 65536 keys and 16384 clips and sounds in all the scene's cutscenes. Saved with the scene or the world. Undoable. The one playing is "
         "replaced at its time.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "seconds"}},
              {"properties", cutscene_properties()}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Cutscene c;
             if (const auto bad = world::load_cutscene(args.dump(), c)) return CommandResult::failure(bad->message);
             // Every entity it names is here (an open world with cells not loaded may hold the rest).
             const bool may_be_elsewhere =
                 state.world != nullptr && state.world->active(state.scene_generation) && !state.world->all_loaded();
             if (!may_be_elsewhere) {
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
                 return CommandResult::failure("a scene's cutscenes have at most " +
                                               std::to_string(world::k_max_scene_cutscene_keys) + " keys and " +
                                               std::to_string(world::k_max_scene_cutscene_events) +
                                               " clips and sounds in all (this would make " + std::to_string(keys) +
                                               " and " + std::to_string(events) + ")");
             }
             std::optional<Cutscene> before;
             usize index = list.size();
             if (existing != nullptr) {
                 index = static_cast<usize>(existing - list.data());
                 before = std::move(*existing);
                 *existing = c;
             } else {
                 list.push_back(c);
             }
             record(state, context, c.name, index, std::move(before), c);
             if (state.cutscenes != nullptr) state.cutscenes->refresh(c);
             Json out = summary_json(state, c);
             out["created"] = existing == nullptr;
             return CommandResult::success(std::move(out));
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
             if (state.cutscenes != nullptr && state.cutscenes->playing() && state.cutscenes->cutscene().name == name) {
                 state.cutscenes->stop();
                 state.cutscenes->apply_camera(state.camera);
             }
             return CommandResult::success({{"removed", name}});
         }});

    add(registry,
        {"get_cutscenes",
         "Lists the scene's cutscenes (`name`, `seconds`, `end`, how many `camera_keys`, `tracks`, `clips` and "
         "`sounds`, and the entities they name that the scene does not have, `missing`), or with `name` that one "
         "in full, as set_cutscene takes it.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"name", name_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 const std::string name = args["name"].get<std::string>();
                 Cutscene* c = find(state.scene.cutscenes, name);
                 if (c == nullptr) return CommandResult::failure("the scene has no cutscene named \"" + name + "\"");
                 Json out = full_json(*c);
                 if (Json missing = missing_entities(state, *c); !missing.empty()) out["missing"] = std::move(missing);
                 return CommandResult::success(std::move(out));
             }
             Json list = Json::array();
             for (const Cutscene& c : state.scene.cutscenes) list.push_back(summary_json(state, c));
             return CommandResult::success({{"cutscenes", std::move(list)}});
         }});

    add(registry,
        {"play_cutscene",
         "Plays one of the scene's cutscenes in the view, from `from` seconds (default 0; events before it do "
         "not fire) at `speed` (0 to 16, default 1; 0 holds it at `from`). While it plays its camera keys drive "
         "the view (the editor's camera, or play's eyes) and hand it back at its end; its tracks move their "
         "entities in the view only (not saved, not on the undo history; back where the scene has them when it "
         "ends); its clips and sounds are played once each as time passes them (as play_animation, speak and "
         "play_sound, on the next frame), also when a long frame jumps over them. Time moves with the game's "
         "frames (a menu over play holds it). One plays at a time: another replaces it. View "
         "state, not undoable. Returns get_cutscene_state.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"from", number(0, world::k_max_cutscene_seconds, "Seconds in to start at. Default 0.")},
                {"speed", number(0, CutsceneState::k_max_speed, "Times as fast. Default 1.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             const std::string error = state.cutscenes->play(state.scene, args["name"].get<std::string>(),
                                                             args.value("from", 0.0), args.value("speed", 1.0f));
             if (!error.empty()) return CommandResult::failure(error);
             state.cutscenes->apply_camera(state.camera);
             return CommandResult::success(state_json(*state.cutscenes));
         }});

    add(registry,
        {"stop_cutscene",
         "Stops the cutscene playing: the view is handed back now (unless something else set it since) and its "
         "entities are back where the scene has them. Returns `stopped` (its name, or null when none played).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             Json stopped = nullptr;
             if (state.cutscenes->playing()) stopped = state.cutscenes->cutscene().name;
             state.cutscenes->stop();
             state.cutscenes->apply_camera(state.camera);
             return CommandResult::success({{"stopped", stopped}});
         }});

    add(registry,
        {"step_cutscene",
         "Moves the cutscene playing on by exactly `seconds` now (0 to 600; not times its speed): the view and "
         "its entities where that time puts them, the events passed fired (played on the next frame). For "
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
         "the `clips_fired` and `sounds_fired` since it started, those `waiting` for the next frame, `failed` "
         "(their command refused: `last_error` says why) and `dropped`.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.cutscenes == nullptr) return no_cutscenes();
             return CommandResult::success(state_json(*state.cutscenes));
         }});
}

} // namespace giant::editor
