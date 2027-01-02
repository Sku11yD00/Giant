// set_sound_emitter, remove_sound_emitter, get_sound_emitters,
// play_sound_emitter, set_reverb_zone, remove_reverb_zone, get_reverb_zones:
// sounds a place makes and how it rings (kept with the scene as
// world::SoundEmitter and world::ReverbZone; heard by AudioState::set_soundscape).
#include "audio_state.h"
#include "editor_commands.h"
#include "play_state.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a sound command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }

Json number_schema(double lo, double hi) { return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}; }

Json vec3_schema(double lo, double hi) {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(lo, hi)}};
}

DVec3 dvec3_of(const Json& p) { return {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()}; }

Json list_schema(usize most) {
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"name", name_schema()},
              {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", most}}},
              {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", most}}}}}};
}

template <typename T>
auto find_named(std::vector<T>& list, const std::string& name) {
    return std::find_if(list.begin(), list.end(), [&](const T& t) { return t.name == name; });
}

// --- Emitters ---------------------------------------------------------------------

Json emitter_json(const EditorState& state, const world::SoundEmitter& e) {
    Json one{{"name", e.name},
             {"sound", e.sound},
             {"position", Json::array({e.position.x, e.position.y, e.position.z})},
             {"entity", e.entity},
             {"loudness", e.loudness},
             {"reach", e.reach},
             {"size", e.size},
             {"occlude", e.occlude},
             {"through", e.through},
             {"playing", e.playing}};
    if (e.entity != 0 && state.scene.find(e.entity) == nullptr) one["entity_missing"] = true;
    if (state.audio != nullptr) {
        if (!state.audio->find(e.sound)) one["missing"] = true; // (no sound by that name loaded yet)
        if (const auto o = state.audio->emitter_playing_override(e.name)) one["playing_now"] = *o;
        const auto& heard = state.audio->emitters_heard();
        const auto it = std::find_if(heard.begin(), heard.end(), [&](const AudioState::EmitterHeard& h) { return h.name == e.name; });
        if (it != heard.end()) {
            one["heard"] = Json{{"slot", it->slot}, {"gain", it->gain}, {"lowpass", it->lowpass}, {"distance", it->distance},
                                {"occluded", it->occluded}};
        }
    }
    return one;
}

template <typename T, typename ToJson>
Json listed(const std::vector<T>& list, const Json& args, ToJson to_json) {
    const usize limit = args.value("limit", usize{100});
    const usize offset = args.value("offset", usize{0});
    const std::string only = args.value("name", std::string());
    Json out = Json::array();
    usize shown = 0;
    for (usize i = 0; i < list.size(); ++i) {
        if (!only.empty()) {
            if (list[i].name == only) out.push_back(to_json(list[i]));
            continue;
        }
        if (i < offset || shown >= limit) continue;
        out.push_back(to_json(list[i]));
        ++shown;
    }
    return out;
}

Json emitters_report(const EditorState& state, const Json& args = Json::object()) {
    Json out{{"emitters", listed(state.scene.sound_emitters, args, [&](const world::SoundEmitter& e) { return emitter_json(state, e); })},
             {"count", state.scene.sound_emitters.size()},
             {"most", world::k_max_sound_emitters}};
    if (state.audio != nullptr) {
        out["heard"] = state.audio->emitters_heard().size();
        out["slots"] = AudioState::k_emitter_slots;
        out["casts"] = state.audio->emitter_casts();
    }
    return out;
}

void put_emitters(EditorState& state, CommandContext& context, std::vector<world::SoundEmitter> to) {
    std::vector<world::SoundEmitter> before = state.scene.sound_emitters;
    state.scene.sound_emitters = to;
    context.record(whole_change(
        state, "sound emitters", [&state, before = std::move(before)] { state.scene.sound_emitters = before; },
        [&state, to = std::move(to)] { state.scene.sound_emitters = to; }));
}

// --- Reverb zones ------------------------------------------------------------------

Json zone_json(const EditorState& state, const world::ReverbZone& z) {
    Json one{{"name", z.name},
             {"shape", world::to_string(z.shape)},
             {"position", Json::array({z.position.x, z.position.y, z.position.z})},
             {"size", Json::array({z.size.x, z.size.y, z.size.z})},
             {"yaw", z.yaw_degrees},
             {"seconds", z.seconds},
             {"wet", z.wet},
             {"blend", z.blend},
             {"enabled", z.enabled}};
    if (state.audio != nullptr) {
        if (const auto& room = state.audio->room(); room && room->zone == z.name) one["listener_in"] = room->weight;
    }
    return one;
}

Json zones_report(const EditorState& state, const Json& args = Json::object()) {
    Json out{{"zones", listed(state.scene.reverb_zones, args, [&](const world::ReverbZone& z) { return zone_json(state, z); })},
             {"count", state.scene.reverb_zones.size()},
             {"most", world::k_max_reverb_zones}};
    if (state.audio != nullptr) {
        if (const auto& room = state.audio->room()) {
            out["room"] = Json{{"zone", room->zone}, {"weight", room->weight}, {"seconds", room->seconds}, {"wet", room->wet}};
        } else {
            out["room"] = nullptr;
        }
    }
    return out;
}

void put_zones(EditorState& state, CommandContext& context, std::vector<world::ReverbZone> to) {
    std::vector<world::ReverbZone> before = state.scene.reverb_zones;
    state.scene.reverb_zones = to;
    context.record(whole_change(
        state, "reverb zones", [&state, before = std::move(before)] { state.scene.reverb_zones = before; },
        [&state, to = std::move(to)] { state.scene.reverb_zones = to; }));
}

// Takes one away by `name`, or all with `all`.
template <typename T, typename Put>
std::optional<std::string> remove_from(std::vector<T> list, const Json& args, const char* what, Put put) {
    std::vector<T> to;
    if (args.value("all", false)) {
        if (args.contains("name")) return std::string("give `name` or `all`, not both");
    } else {
        if (!args.contains("name")) return std::string("give the ") + what + "'s `name` (or `all` true)";
        const std::string name = args["name"].get<std::string>();
        to = std::move(list);
        const auto at = find_named(to, name);
        if (at == to.end()) return "there is no " + std::string(what) + " '" + name + "'";
        to.erase(at);
    }
    put(std::move(to));
    return std::nullopt;
}

} // namespace

void register_sound_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_sound_emitter",
         "Makes or changes a sound emitter (s&box's sound point, Unity's AudioSource): a sound played round and round "
         "from a place, heard by distance and muffled through walls (a stream, a radio, a fire, a generator's hum). Heard "
         "in the editor and in play. `name` names it (a new name makes one, which needs `sound` and `position`); only "
         "the fields given change. `sound` a sound's name (load_sound's, or one made here: river, sea, lapping, tone, ...; "
         "one not loaded yet is kept, silent until it is; 1 to 64 bytes); `position` [x, y, z] metres, or with `entity` (an id; 0: none) "
         "an offset from where that entity is drawn (it moves with it; one not here, as in a world's cell not loaded, "
         "is silent until it is: get_sound_emitters `entity_missing`); `loudness` its level at 1 m (0 to 100, default 1); "
         "`reach` metres it is heard to (1 to 5000, default 40), faded out over its last fifth; `size` metres within "
         "which it is heard from all round (0 to 100: a waterfall, a crowd); `occlude` (default true): when something "
         "stands between it and the listener (bodies or the ground, not characters) it is heard at `through` of its "
         "level (0 to 1, default 0.15) with its highs over 900 Hz gone; `playing` false keeps it silent "
         "(play_sound_emitter turns one on or off while playing). The 12 loudest where the listener is are heard at once. "
         "At most 1024. Saved with the scene or world. Undoable. Returns the emitter as get_sound_emitters shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"sound", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_sound_name_bytes}}},
                {"position", vec3_schema(-1e8, 1e8)},
                {"entity", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_any_entity_id}}},
                {"loudness", number_schema(0, world::k_max_sound_loudness)},
                {"reach", number_schema(1, world::k_max_sound_reach)},
                {"size", number_schema(0, 100)},
                {"occlude", {{"type", "boolean"}}},
                {"through", number_schema(0, 1)},
                {"playing", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::SoundEmitter> to = state.scene.sound_emitters;
             auto at = find_named(to, name);
             if (at == to.end()) {
                 if (!args.contains("sound") || !args.contains("position")) {
                     return CommandResult::failure("a new emitter needs a `sound` and a `position`");
                 }
                 if (to.size() >= world::k_max_sound_emitters) {
                     return CommandResult::failure("there are 1024 emitters already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::SoundEmitter& e = *at;
             if (args.contains("sound")) e.sound = args["sound"].get<std::string>();
             if (args.contains("position")) e.position = dvec3_of(args["position"]);
             if (args.contains("entity")) {
                 e.entity = args["entity"].get<u64>(); // (one not here, as in a world's cell not loaded: silent till it is)
             }
             if (args.contains("loudness")) e.loudness = args["loudness"].get<float>();
             if (args.contains("reach")) e.reach = args["reach"].get<float>();
             if (args.contains("size")) e.size = args["size"].get<float>();
             if (args.contains("occlude")) e.occlude = args["occlude"].get<bool>();
             if (args.contains("through")) e.through = args["through"].get<float>();
             if (args.contains("playing")) e.playing = args["playing"].get<bool>();
             if (std::string problem = world::sound_emitter_problem(e); !problem.empty()) {
                 return CommandResult::failure(std::move(problem));
             }
             const world::SoundEmitter made = e;
             if (to != state.scene.sound_emitters) put_emitters(state, context, std::move(to));
             return CommandResult::success(emitter_json(state, made));
         }});

    add(registry,
        {"remove_sound_emitter",
         "Takes a sound emitter away (set_sound_emitter) by `name`, or every one with `all` true. Undoable. Returns "
         "get_sound_emitters's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const auto error = remove_from(state.scene.sound_emitters, args, "emitter", [&](std::vector<world::SoundEmitter> to) {
                 if (to != state.scene.sound_emitters) put_emitters(state, context, std::move(to));
             });
             if (error) return CommandResult::failure(*error);
             if (state.audio != nullptr) state.audio->keep_emitter_overrides(state.scene);
             return CommandResult::success(emitters_report(state));
         }});

    add(registry,
        {"get_sound_emitters",
         "The sound emitters (set_sound_emitter) in the order they were made: each one's sound (`missing`: none of "
         "that name loaded), place, entity, loudness, reach, size, occlude, through, playing (`playing_now`: as a game "
         "set it this play) and, when heard now, `heard` {slot, gain, lowpass Hz, distance, occluded}. `name`: that "
         "one only; else `limit` (default 100) from `offset`. With them `count`, `most`, and `heard` (how many are "
         "heard now, at most `slots`), `casts` (rays cast for them, ever).",
         list_schema(world::k_max_sound_emitters),
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 std::vector<world::SoundEmitter>& list = state.scene.sound_emitters;
                 if (find_named(list, args["name"].get<std::string>()) == list.end()) {
                     return CommandResult::failure("there is no emitter '" + args["name"].get<std::string>() + "'");
                 }
             }
             return CommandResult::success(emitters_report(state, args));
         }});

    add(registry,
        {"play_sound_emitter",
         "Turns a sound emitter (set_sound_emitter) on or off for this play only, as a game does (a key or a trigger "
         "zone may run it: a radio switched on, a generator that dies): `name`, `playing` (default true). The saved "
         "emitter is left as it is (set_sound_emitter `playing` for that); play stopping forgets it. Fails when not "
         "playing. Returns {name, playing}.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", name_schema()}, {"playing", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.audio == nullptr) return CommandResult::failure("sound is not available here");
             if (state.play == nullptr || !state.play->playing()) {
                 return CommandResult::failure("not playing (set_sound_emitter `playing` changes the saved emitter)");
             }
             const std::string name = args["name"].get<std::string>();
             if (find_named(state.scene.sound_emitters, name) == state.scene.sound_emitters.end()) {
                 return CommandResult::failure("there is no emitter '" + name + "'");
             }
             const bool playing = args.value("playing", true);
             state.audio->set_emitter_playing(name, playing);
             return CommandResult::success(Json{{"name", name}, {"playing", playing}});
         }});

    add(registry,
        {"set_reverb_zone",
         "Makes or changes a reverb zone (Unity's AudioReverbZone, Steam Audio's baked reverb in s&box): a box or "
         "sphere that, while the listener is inside it, gives every sound heard its own tail: a cave's long one, a "
         "small room's short one, a cathedral's. `name` names it (a new name makes one, which needs `position`); only "
         "the fields given change. `shape` box (default) or sphere; `position` its middle [x, y, z] metres; `size` "
         "[x, y, z] a box's sides, or one number for all three (a sphere: x across; default 10 x 4 x 10); `yaw` "
         "degrees a box is turned about up; `seconds` the tail's length to silence (0.1 to 12, default 1.5); `wet` "
         "how much of each sound's direct level goes into it (0 to 2, default 0.3); `blend` metres in from its "
         "edges over which it fades in (0 to 100, default 1). Where zones overlap, the one the listener is most in "
         "wins (ties: the smaller); a blend past half its smallest side reaches full at its middle. Sounds played while the listener is outside are traced as before. `enabled` "
         "false: kept but not heard. At most 256. Saved with the scene or world. Undoable. Returns the zone as "
         "get_reverb_zones shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"shape", {{"type", "string"}, {"enum", {"box", "sphere"}}}},
                {"position", vec3_schema(-1e8, 1e8)},
                {"size", {{"type", {"array", "number"}}}}, // (one number, or three: checked below)
                {"yaw", number_schema(-360, 360)},
                {"seconds", number_schema(0.1, world::k_max_reverb_seconds)},
                {"wet", number_schema(0, 2)},
                {"blend", number_schema(0, 100)},
                {"enabled", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::ReverbZone> to = state.scene.reverb_zones;
             auto at = find_named(to, name);
             if (at == to.end()) {
                 if (!args.contains("position")) return CommandResult::failure("a new zone needs a `position`");
                 if (to.size() >= world::k_max_reverb_zones) {
                     return CommandResult::failure("there are 256 reverb zones already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::ReverbZone& z = *at;
             if (args.contains("shape")) z.shape = *world::reverb_shape_from_string(args["shape"].get<std::string>());
             if (args.contains("position")) z.position = dvec3_of(args["position"]);
             if (args.contains("size")) {
                 const Json& s = args["size"];
                 const auto side = [](const Json& v) {
                     return v.is_number() && v.get<double>() >= 0.01 && v.get<double>() <= world::k_max_reverb_zone_size;
                 };
                 if (side(s)) {
                     z.size = Vec3{s.get<float>(), s.get<float>(), s.get<float>()};
                 } else if (s.is_array() && s.size() == 3 && side(s[0]) && side(s[1]) && side(s[2])) {
                     z.size = Vec3{s[0].get<float>(), s[1].get<float>(), s[2].get<float>()};
                 } else {
                     return CommandResult::failure("`size` is one number or three, each 0.01 to 100000 m");
                 }
             }
             if (args.contains("yaw")) z.yaw_degrees = args["yaw"].get<float>();
             if (args.contains("seconds")) z.seconds = args["seconds"].get<float>();
             if (args.contains("wet")) z.wet = args["wet"].get<float>();
             if (args.contains("blend")) z.blend = args["blend"].get<float>();
             if (args.contains("enabled")) z.enabled = args["enabled"].get<bool>();
             if (std::string problem = world::reverb_zone_problem(z); !problem.empty()) {
                 return CommandResult::failure(std::move(problem));
             }
             const world::ReverbZone made = z;
             if (to != state.scene.reverb_zones) put_zones(state, context, std::move(to));
             return CommandResult::success(zone_json(state, made));
         }});

    add(registry,
        {"remove_reverb_zone",
         "Takes a reverb zone away (set_reverb_zone) by `name`, or every one with `all` true. Undoable. Returns "
         "get_reverb_zones's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const auto error = remove_from(state.scene.reverb_zones, args, "reverb zone", [&](std::vector<world::ReverbZone> to) {
                 if (to != state.scene.reverb_zones) put_zones(state, context, std::move(to));
             });
             if (error) return CommandResult::failure(*error);
             return CommandResult::success(zones_report(state));
         }});

    add(registry,
        {"get_reverb_zones",
         "The reverb zones (set_reverb_zone) in the order they were made: each one's shape, place, size, yaw, "
         "seconds, wet, blend, enabled (`listener_in`: how much it has the listener now, 0 to 1). `name`: that one "
         "only; else `limit` (default 100) from `offset`. With them `count`, `most` and `room`: the zone the listener "
         "is in now {zone, weight, seconds, wet} (null: none; as of the last frame).",
         list_schema(world::k_max_reverb_zones),
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 std::vector<world::ReverbZone>& list = state.scene.reverb_zones;
                 if (find_named(list, args["name"].get<std::string>()) == list.end()) {
                     return CommandResult::failure("there is no reverb zone '" + args["name"].get<std::string>() + "'");
                 }
             }
             return CommandResult::success(zones_report(state, args));
         }});
}

} // namespace giant::editor
