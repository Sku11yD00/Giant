// Look zones' commands (world/look_zone.h): set_look_zone, remove_look_zone,
// get_look_zones; and lay_zone_look, which puts the look of the places the
// view stands in over the frame's render settings.
#include "editor_commands.h"

#include "giant/core/assert.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace giant::editor {

void lay_zone_look(render::RenderSettings& s, const world::ZoneLook& look) {
    const auto held = [](float v, float lo, float hi, float otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; };
    s.grade_temperature = held(s.grade_temperature + look.temperature, -1.0f, 1.0f, 0.0f);
    s.grade_tint = held(s.grade_tint + look.tint, -1.0f, 1.0f, 0.0f);
    const auto each = [&](Vec3& to, const Vec3& by, bool times, float lo, float hi, float otherwise) {
        to.x = held(times ? to.x * by.x : to.x + by.x, lo, hi, otherwise);
        to.y = held(times ? to.y * by.y : to.y + by.y, lo, hi, otherwise);
        to.z = held(times ? to.z * by.z : to.z + by.z, lo, hi, otherwise);
    };
    each(s.grade_lift, look.lift, false, -0.5f, 0.5f, 0.0f);
    each(s.grade_gamma, look.gamma, true, 0.25f, 4.0f, 1.0f);
    each(s.grade_gain, look.gain, true, 0.0f, 4.0f, 1.0f);
    if (look.vignette > 0.0f) {
        const float had = held(s.vignette, 0.0f, 1.0f, 0.0f);
        s.vignette = held(1.0f - (1.0f - had) * (1.0f - look.vignette), 0.0f, 1.0f, 0.0f);
        // (Where it begins: each one's by its share of the darkening.)
        const float share = had / (had + look.vignette);
        s.vignette_start = held(look.vignette_start + (s.vignette_start - look.vignette_start) * share, 0.0f, 0.95f, 0.4f);
    }
    if (look.film_grain > 0.0f) {
        s.film_grain = held(1.0f - (1.0f - held(s.film_grain, 0.0f, 1.0f, 0.0f)) * (1.0f - look.film_grain), 0.0f, 1.0f, 0.0f);
    }
    // (Its exposure is not a setting's: zone_exposure, on the frame's light.)
    s.tone_saturation = held(s.tone_saturation * look.saturation, 0.0f, 2.0f, 1.0f);
    s.tone_contrast = held(s.tone_contrast * look.contrast, 0.5f, 2.0f, 1.0f);
}

float zone_exposure(const world::ZoneLook& look) {
    return std::isfinite(look.exposure) ? std::exp2(std::clamp(look.exposure, -8.0f, 8.0f)) : 1.0f;
}

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "a look zone command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }
Json number_schema(double lo, double hi) { return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}}; }
Json vec3_schema(double lo, double hi) {
    return {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", number_schema(lo, hi)}};
}
Json triple(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }
Vec3 vec3_of(const Json& p) { return {p[0].get<float>(), p[1].get<float>(), p[2].get<float>()}; }

Json look_json(const world::ZoneLook& l) {
    return {{"temperature", l.temperature}, {"tint", l.tint},         {"lift", triple(l.lift)},     {"gamma", triple(l.gamma)},
            {"gain", triple(l.gain)},       {"vignette", l.vignette}, {"vignette_start", l.vignette_start},
            {"film_grain", l.film_grain},   {"exposure", l.exposure}, {"saturation", l.saturation}, {"contrast", l.contrast}};
}

Json zone_json(const EditorState& state, const world::LookZone& z) {
    Json one = look_json(z.look);
    one["name"] = z.name;
    one["shape"] = world::to_string(z.shape);
    one["position"] = Json::array({z.position.x, z.position.y, z.position.z});
    one["size"] = triple(z.size);
    one["yaw"] = z.yaw_degrees;
    one["blend"] = z.blend;
    one["strength"] = z.strength;
    one["enabled"] = z.enabled;
    one["view_in"] = world::look_zone_weight(z, state.camera.position);
    return one;
}

Json zones_report(const EditorState& state, const Json& args = Json::object()) {
    const usize limit = args.value("limit", usize{100});
    const usize offset = args.value("offset", usize{0});
    const std::string only = args.value("name", std::string());
    Json zones = Json::array();
    usize shown = 0;
    const std::vector<world::LookZone>& list = state.scene.look_zones;
    for (usize i = 0; i < list.size(); ++i) {
        if (!only.empty()) {
            if (list[i].name == only) zones.push_back(zone_json(state, list[i]));
            continue;
        }
        if (i < offset || shown >= limit) continue;
        zones.push_back(zone_json(state, list[i]));
        ++shown;
    }
    usize inside = 0;
    const world::ZoneLook now = world::look_at(list, state.camera.position, &inside);
    Json out{{"zones", std::move(zones)}, {"count", list.size()}, {"most", world::k_max_look_zones}, {"view_in", inside}};
    if (inside > 0) out["look"] = look_json(now);
    else out["look"] = nullptr;
    return out;
}

void put_zones(EditorState& state, CommandContext& context, std::vector<world::LookZone> to) {
    std::vector<world::LookZone> before = state.scene.look_zones;
    state.scene.look_zones = to;
    context.record(whole_change(
        state, "look zones", [&state, before = std::move(before)] { state.scene.look_zones = before; },
        [&state, to = std::move(to)] { state.scene.look_zones = to; }));
}

auto find_named(std::vector<world::LookZone>& list, const std::string& name) {
    return std::find_if(list.begin(), list.end(), [&](const world::LookZone& z) { return z.name == name; });
}

} // namespace

void register_look_zone_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry,
        {"set_look_zone",
         "Makes or changes a look zone (Unity's local Volume, Godot's WorldEnvironment for a place): a box or sphere "
         "that gives the picture its own look while the view is inside it, in the editor and in play: a cave cool and "
         "dim, a desert warm, a dream with dark corners. `name` names it (a new name makes one, which needs "
         "`position`); only the fields given change. `shape` box (default) or sphere; `position` its middle [x, y, z] "
         "metres; `size` [x, y, z] a box's sides, or one number for all three (a sphere: x across; default 10 x 4 x "
         "10); `yaw` degrees a box is turned about up; `blend` metres in from its edges over which it fades in (0 to "
         "100, default 2; past half its smallest side: full at its middle); `strength` how much of it at most (0 to 1, "
         "default 1); `enabled` false: kept but not seen. Its look, laid over the view's render settings "
         "(set_render_settings; never written into them), each nothing by default: `temperature` (-1 cool to 1 warm) "
         "and `tint` (-1 green to 1 magenta) added to the white balance; `lift` [r, g, b] (-0.5 to 0.5) added to the "
         "darks; `gamma` [r, g, b] (0.25 to 4) and `gain` [r, g, b] (0 to 4) times the middle and all; `vignette` (0 to "
         "1) from `vignette_start` (0 to 0.95, default 0.4); `film_grain` (0 to 1); `exposure` stops added (-8 to 8: the "
         "frame's light times 2 to that, at once and whatever auto exposure does or its limits are); `saturation` (0 to 2) and `contrast` (0.5 to 2) times the tone mapper's. Zones the "
         "view is in together all apply, one over the other, in any order the same (sums and products; together held to what "
         "one zone may ask). It costs a few numbers a frame, no pass and no texture. "
         "At most 256. Saved with the scene or world. Undoable. Returns the zone as get_look_zones shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"shape", {{"type", "string"}, {"enum", {"box", "sphere"}}}},
                {"position", vec3_schema(-1e8, 1e8)},
                {"size", {{"type", {"array", "number"}}}}, // (one number, or three: checked below)
                {"yaw", number_schema(-360, 360)},
                {"blend", number_schema(0, 100)},
                {"strength", number_schema(0, 1)},
                {"enabled", {{"type", "boolean"}}},
                {"temperature", number_schema(-1, 1)},
                {"tint", number_schema(-1, 1)},
                {"lift", vec3_schema(-0.5, 0.5)},
                {"gamma", vec3_schema(0.25, 4)},
                {"gain", vec3_schema(0, 4)},
                {"vignette", number_schema(0, 1)},
                {"vignette_start", number_schema(0, 0.95)},
                {"film_grain", number_schema(0, 1)},
                {"exposure", number_schema(-8, 8)},
                {"saturation", number_schema(0, 2)},
                {"contrast", number_schema(0.5, 2)}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             std::vector<world::LookZone> to = state.scene.look_zones;
             auto at = find_named(to, name);
             if (at == to.end()) {
                 if (!args.contains("position")) return CommandResult::failure("a new zone needs a `position`");
                 if (to.size() >= world::k_max_look_zones) {
                     return CommandResult::failure("there are 256 look zones already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
             }
             world::LookZone& z = *at;
             if (args.contains("shape")) z.shape = *world::reverb_shape_from_string(args["shape"].get<std::string>());
             if (args.contains("position")) {
                 const Json& p = args["position"];
                 z.position = DVec3{p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
             }
             if (args.contains("size")) {
                 const Json& s = args["size"];
                 const auto side = [](const Json& v) {
                     return v.is_number() && v.get<double>() >= 0.01 && v.get<double>() <= world::k_max_reverb_zone_size;
                 };
                 if (side(s)) {
                     z.size = Vec3{s.get<float>(), s.get<float>(), s.get<float>()};
                 } else if (s.is_array() && s.size() == 3 && side(s[0]) && side(s[1]) && side(s[2])) {
                     z.size = vec3_of(s);
                 } else {
                     return CommandResult::failure("`size` is one number or three, each 0.01 to 100000 m");
                 }
             }
             if (args.contains("yaw")) z.yaw_degrees = args["yaw"].get<float>();
             if (args.contains("blend")) z.blend = args["blend"].get<float>();
             if (args.contains("strength")) z.strength = args["strength"].get<float>();
             if (args.contains("enabled")) z.enabled = args["enabled"].get<bool>();
             world::ZoneLook& l = z.look;
             if (args.contains("temperature")) l.temperature = args["temperature"].get<float>();
             if (args.contains("tint")) l.tint = args["tint"].get<float>();
             if (args.contains("lift")) l.lift = vec3_of(args["lift"]);
             if (args.contains("gamma")) l.gamma = vec3_of(args["gamma"]);
             if (args.contains("gain")) l.gain = vec3_of(args["gain"]);
             if (args.contains("vignette")) l.vignette = args["vignette"].get<float>();
             if (args.contains("vignette_start")) l.vignette_start = args["vignette_start"].get<float>();
             if (args.contains("film_grain")) l.film_grain = args["film_grain"].get<float>();
             if (args.contains("exposure")) l.exposure = args["exposure"].get<float>();
             if (args.contains("saturation")) l.saturation = args["saturation"].get<float>();
             if (args.contains("contrast")) l.contrast = args["contrast"].get<float>();
             if (std::string problem = world::look_zone_problem(z); !problem.empty()) {
                 return CommandResult::failure(std::move(problem));
             }
             const world::LookZone made = z;
             if (to != state.scene.look_zones) put_zones(state, context, std::move(to));
             return CommandResult::success(zone_json(state, made));
         }});

    add(registry,
        {"remove_look_zone",
         "Takes a look zone away (set_look_zone) by `name`, or every one with `all` true. Undoable. Returns "
         "get_look_zones's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::LookZone> to;
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the look zone's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 to = state.scene.look_zones;
                 const auto at = find_named(to, name);
                 if (at == to.end()) return CommandResult::failure("there is no look zone '" + name + "'");
                 to.erase(at);
             }
             if (to != state.scene.look_zones) put_zones(state, context, std::move(to));
             return CommandResult::success(zones_report(state));
         }});

    add(registry,
        {"get_look_zones",
         "The look zones (set_look_zone) in the order they were made: each one's shape, place, size, yaw, blend, "
         "strength, enabled and look (`view_in`: how much it has the view now, 0 to 1). `name`: that one only; else "
         "`limit` (default 100) from `offset`. With them `count`, `most`, `view_in` (how many have the view) and `look`: "
         "what they lay over the render settings together where the view is (null: none).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"name", name_schema()},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_max_look_zones}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_look_zones}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             if (args.contains("name")) {
                 std::vector<world::LookZone>& list = state.scene.look_zones;
                 if (find_named(list, args["name"].get<std::string>()) == list.end()) {
                     return CommandResult::failure("there is no look zone '" + args["name"].get<std::string>() + "'");
                 }
             }
             return CommandResult::success(zones_report(state, args));
         }});
}

} // namespace giant::editor
