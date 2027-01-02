// Weather zones' commands (world/weather_zone.h): set_weather_zone,
// remove_weather_zone, use_weather_zones, get_weather_zones: places with a weather of their own.
// Scene data (saved, undoable); a change can come in over seconds (view only:
// the scene holds where it is going).
#include "editor_commands.h"
#include "game_saves.h"
#include "ui/weather_zone_things.h"
#include "weather_state.h"

#include "giant/core/assert.h"
#include "giant/world/weather.h"
#include "giant/world/weather_zone.h"

#include <algorithm>
#include <cmath>
#include <memory>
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
    GIANT_ASSERT(added, "a weather zone command is registered twice");
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes}}; }
Json number(double lo, double hi, const char* description) {
    return {{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", description}};
}

Json local_json(const world::LocalWeather& w) {
    return {{"cloud_cover", w.cloud_cover},     {"cloud_density", w.cloud_density}, {"wind_direction_degrees", w.wind_direction_degrees},
            {"wind_speed", w.wind_speed},       {"fog_density", w.fog_density},     {"fog_height", w.fog_height},
            {"haze", w.haze},                   {"dust", w.dust},                   {"precipitation", w.precipitation}, {"temperature", w.temperature},
            {"wetness", w.wetness},             {"snow_cover", w.snow_cover},       {"ice", w.ice}};
}

// How much a zone has the view now: as shown (mid-change), else as set.
float in_view(const EditorState& state, const world::WeatherZone& z) {
    const float on = state.weather != nullptr && state.weather->zones_on_remaining() > 0.0 ? state.weather->zones_share() : weather_zones_on(state) ? 1.0f : 0.0f;
    if (state.weather != nullptr && state.weather->zone_remaining(z.name) > 0.0) {
        for (const WeatherState::Zone& shown : state.weather->zones()) {
            if (shown.zone.name == z.name) return world::weather_zone_weight(shown.zone, state.camera.position.x, state.camera.position.z) * on;
        }
    }
    return world::weather_zone_weight(z, state.camera.position.x, state.camera.position.z) * on;
}

Json zone_json(const EditorState& state, const world::WeatherZone& z) {
    Json one{{"name", z.name},     {"x", z.x},
             {"z", z.z},           {"radius", z.radius},
             {"edge", z.edge},     {"strength", z.strength},
             {"enabled", z.enabled}, {"weather", local_json(z.weather)},
             {"view_in", in_view(state, z)}};
    // The ground there now, whoever is near it (null: not shown yet).
    one["ground"] = nullptr;
    if (state.weather != nullptr) {
        for (const WeatherState::Zone& shown : state.weather->zones()) {
            if (shown.zone.name != z.name) continue;
            one["ground"] = {{"wetness", shown.ground.wetness}, {"snow_cover", shown.ground.snow_cover}, {"ice", shown.ground.ice}};
        }
    }
    return one;
}

Json zones_report(const EditorState& state, const std::string& only = {}) {
    Json zones = Json::array();
    usize inside = 0;
    const std::vector<world::WeatherZone>& list = state.scene.weather_zones;
    for (const world::WeatherZone& z : list) {
        if (in_view(state, z) > 0.0f) ++inside;
        if (only.empty() || z.name == only) zones.push_back(zone_json(state, z));
    }
    return {{"zones", std::move(zones)},
            {"count", list.size()},
            {"most", world::k_max_weather_zones},
            {"view_in", inside},
            {"on", weather_zones_on(state)},
            {"scene_has_weather", weather_round_zones(state).has_value()}};
}

void put_zones(EditorState& state, CommandContext& context, std::vector<world::WeatherZone> to) {
    std::vector<world::WeatherZone> before = state.scene.weather_zones;
    state.scene.weather_zones = to;
    context.record(whole_change(
        state, "weather zones", [&state, before = std::move(before)] { state.scene.weather_zones = before; },
        [&state, to = std::move(to)] { state.scene.weather_zones = to; }));
}

// A zone as it was when the newest undo step on it began.
struct Sizing {
    u64 group = 0;
    std::string name{};
    float radius = 1.0f;
    float edge = 1.0f;
};

// A zone's other name, in the scene and in the weather shown (so it goes on as it is), there and back.
void rename_zone(EditorState& state, CommandContext& context, const std::string& from, const std::string& to) {
    const auto call = [&state](const std::string& was, const std::string& is) {
        std::vector<world::WeatherZone>& zones = state.scene.weather_zones;
        const auto named = [&zones](const std::string& name) {
            return std::find_if(zones.begin(), zones.end(), [&](const world::WeatherZone& z) { return z.name == name; });
        };
        // (Taken since by one made without an undo step, a script's: two of one name could not be read back.)
        const auto one = named(was);
        if (one == zones.end() || named(is) != zones.end()) return;
        one->name = is;
        if (state.weather != nullptr) state.weather->rename_zone(was, *one);
    };
    call(from, to);
    context.record(again_change(state, [call, from, to] { call(to, from); }, [call, from, to] { call(from, to); }));
}

auto find_named(std::vector<world::WeatherZone>& list, const std::string& name) {
    return std::find_if(list.begin(), list.end(), [&](const world::WeatherZone& z) { return z.name == name; });
}

} // namespace

bool weather_zones_on(const EditorState& state) {
    return state.saves != nullptr ? state.saves->weather_zones_on(state.scene) : !state.scene.weather_everywhere;
}

const std::optional<world::Weather>& weather_round_zones(const EditorState& state) {
    return state.saves != nullptr && state.saves->weather() != nullptr ? *state.saves->weather() : state.scene.weather;
}

void register_weather_zone_commands(ai::CommandRegistry& registry, EditorState& state) {
    // (Again on another registry over the same state, as tests do: the kind is there already.)
    (void)state.placed.add(weather_zone_kind(state));
    Json presets = Json::array();
    for (const std::string_view name : world::weather_preset_names()) presets.push_back(std::string(name));
    add(registry,
        {"set_weather_zone",
         "Makes or changes a weather zone, by `name`: a circle on the ground with a weather of its own in the scene's "
         "(a snowed-in pass, a wood always in fog, a rainy coast), whatever the height. A new one stands at `x`, `z` "
         "(default: under the view), `radius` metres (default 600) with its weather coming in over `edge` metres in "
         "from the rim (default a third of the radius), and starts from `preset` if given, else from the scene's "
         "weather; then the fields given are set, the rest stay. A zone sets only what belongs to a place: clouds' "
         "cover and density, wind near the ground, fog, haze, rain or snow, temperature, and its ground, which wets, "
         "dries, snows over and thaws under the zone's own weather whether anyone is there or not. The clouds' "
         "height, size and drift, thunderstorms, high clouds, rainbow and aurora are the scene's (set_weather), one "
         "sky for all. Where zones meet, the later made lies over the earlier. `strength` 0 to 1; `enabled` false: "
         "kept but not there. `over_seconds` brings the change in over that long (a new one comes up from nothing; a "
         "changed place or radius travels there). Needs a scene with weather to show. At most 64. Saved with the "
         "scene or world. Undoable. Returns the zone as get_weather_zones shows it.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties",
               {{"name", name_schema()},
                {"new_name", {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_name_bytes},
                              {"description", "Another name for it; it goes on as it is. Given with nothing but `name`."}}},
                {"preset", {{"enum", presets}, {"description", "A weather to start from."}}},
                {"x", number(-1e8, 1e8, "World metres: its middle.")},
                {"z", number(-1e8, 1e8, "World metres: its middle.")},
                {"radius", number(world::k_least_zone_radius, world::k_most_zone_radius, "Metres: none of it from here out.")},
                {"position", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}}, {"minItems", 3}, {"maxItems", 3},
                              {"description", "In place of `x` and `z`: [x, height, z]; the height is not used."}}},
                {"size", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1e9}}}, {"minItems", 3}, {"maxItems", 3},
                          {"description", "In place of `radius`: [width, height, depth] in metres. It is round: of the two across, "
                                          "the one that changes says how wide it is (a new one: the larger), held to the radii it may have; the height is not used."}}},
                {"edge", number(1, world::k_most_zone_radius, "Metres in from the rim over which it comes in, at most the radius.")},
                {"strength", number(0, 1, "How much of it at most. Default 1.")},
                {"enabled", {{"type", "boolean"}}},
                {"cloud_cover", number(0, 1, "0 clear to 1 overcast.")},
                {"cloud_density", number(0, 1, "How thick and dark the clouds are.")},
                {"wind_direction_degrees", number(-360, 360, "Where the wind blows to (0 north, 90 east).")},
                {"wind_speed", number(0, 200, "Metres a second.")},
                {"fog_density", number(0, 1, "Ground fog: 0.6 hides things about 85 m away, 1 about 15 m.")},
                {"fog_height", number(1, 10000, "Metres: the fog thins by half each this much higher.")},
                {"haze", number(0, 10, "Fine dust and moisture in the air.")},
                {"dust", number(0, 1, "Dust or sand blown through it (0.8: a sandstorm, a brown wall from outside); its colour is the scene's dust_color.")},
                {"precipitation", number(0, 1, "How hard it rains or snows.")},
                {"temperature", number(-50, 50, "Degrees Celsius: snow at -1 and below, rain at 2 and above.")},
                {"wetness", number(0, 1, "How wet its ground is, now and as the scene starts.")},
                {"snow_cover", number(0, 1, "How much snow lies there, now and as the scene starts.")},
                {"ice", number(0, 1, "How much its still water is frozen over, now and as the scene starts.")},
                {"over_seconds", number(0, 3600, "Bring the change in over this long. Default 0.")}}}},
         false,
         [&state, sizing = std::make_shared<Sizing>()](const Json& args, CommandContext& context) {
             const std::string name = args["name"].get<std::string>();
             if (args.contains("new_name")) {
                 const std::string to = args["new_name"].get<std::string>();
                 if (args.size() != 2) return CommandResult::failure("give `new_name` with `name` alone");
                 const auto one = find_named(state.scene.weather_zones, name);
                 if (one == state.scene.weather_zones.end()) return CommandResult::failure("there is no weather zone '" + name + "'");
                 if (to != name) {
                     if (find_named(state.scene.weather_zones, to) != state.scene.weather_zones.end()) {
                         return CommandResult::failure("there is a weather zone '" + to + "' already");
                     }
                     world::WeatherZone called = *one;
                     called.name = to;
                     if (std::string problem = world::weather_zone_problem(called); !problem.empty()) return CommandResult::failure(std::move(problem));
                     rename_zone(state, context, name, to);
                 }
                 return CommandResult::success(zone_json(state, *find_named(state.scene.weather_zones, to)));
             }
             if (args.contains("position") && (args.contains("x") || args.contains("z"))) {
                 return CommandResult::failure("give `position`, or `x` and `z`, not both");
             }
             if (args.contains("size") && args.contains("radius")) return CommandResult::failure("give `size` or `radius`, not both");
             std::vector<world::WeatherZone> to = state.scene.weather_zones;
             auto at = find_named(to, name);
             const bool made = at == to.end();
             if (made && args.contains("existing")) return CommandResult::failure("the zone is gone"); // (again_with below)
             if (made) {
                 if (to.size() >= world::k_max_weather_zones) {
                     return CommandResult::failure("there are " + std::to_string(world::k_max_weather_zones) +
                                                   " weather zones already (the most): remove one");
                 }
                 to.push_back({});
                 at = to.end() - 1;
                 at->name = name;
                 at->x = state.camera.position.x;
                 at->z = state.camera.position.z;
                 at->weather = world::local_weather(weather_round_zones(state).value_or(world::Weather{}));
             }
             world::WeatherZone& z = *at;
             if (args.contains("preset")) {
                 const std::optional<world::Weather> p = world::weather_preset(args["preset"].get<std::string>());
                 if (!p) return CommandResult::failure("no such preset");
                 z.weather = world::local_weather(*p);
             }
             z.x = args.value("x", z.x);
             z.z = args.value("z", z.z);
             if (args.contains("position")) {
                 z.x = args["position"][0].get<double>();
                 z.z = args["position"][2].get<double>();
             }
             // (From where a drag began, or an edge held at 1 m while it was small would come back wide.)
             const bool dragged = context.merging() && sizing->group == context.merge_group() && sizing->name == name;
             if (!dragged) *sizing = {context.merge_group(), name, z.radius, z.edge};
             z.radius = args.value("radius", z.radius);
             if (args.contains("size")) {
                 const float wide = 0.5f * args["size"][0].get<float>(), deep = 0.5f * args["size"][2].get<float>();
                 const float changed = made ? std::max(wide, deep) : std::abs(wide - z.radius) >= std::abs(deep - z.radius) ? wide : deep;
                 z.radius = std::clamp(changed, world::k_least_zone_radius, world::k_most_zone_radius);
             }
             // (Not given: a third of a new one's radius; an old one's, in proportion as it is sized, else never past its new radius.)
             z.edge = args.contains("edge") ? args["edge"].get<float>() : made ? z.radius / 3.0f : args.contains("size") ? std::clamp(sizing->edge * (z.radius / sizing->radius), 1.0f, z.radius) : std::min(z.edge, z.radius);
             z.strength = args.value("strength", z.strength);
             z.enabled = args.value("enabled", z.enabled);
             const auto field = [&args](const char* key, float& out) { out = args.value(key, out); };
             world::LocalWeather& w = z.weather;
             field("cloud_cover", w.cloud_cover);
             field("cloud_density", w.cloud_density);
             field("wind_direction_degrees", w.wind_direction_degrees);
             field("wind_speed", w.wind_speed);
             field("fog_density", w.fog_density);
             field("fog_height", w.fog_height);
             field("haze", w.haze);
             field("dust", w.dust);
             field("precipitation", w.precipitation);
             field("temperature", w.temperature);
             field("wetness", w.wetness);
             field("snow_cover", w.snow_cover);
             field("ice", w.ice);
             if (std::string problem = world::weather_zone_problem(z); !problem.empty()) {
                 return CommandResult::failure(std::move(problem));
             }
             const world::WeatherZone set = z;
             if (state.weather != nullptr) {
                 if (made) state.weather->new_zone(set);
                 state.weather->transition_zone(name, args.value("over_seconds", 0.0));
                 // Ground values given: the ground is there now, the others as the weather has left them.
                 const auto given = [&](const char* key, float value) { return args.contains(key) ? std::optional<float>(value) : std::nullopt; };
                 if (!made) {
                     state.weather->change_zone_ground(name, given("wetness", w.wetness), given("snow_cover", w.snow_cover), given("ice", w.ice));
                 }
                 // One made without a weather of its own: its ground goes on from the ground there now.
                 if (made && !args.contains("preset") && state.weather->ground_on()) {
                     state.weather->set_zone_ground(name, state.weather->ground_at(set.x, set.z));
                     state.weather->change_zone_ground(name, given("wetness", w.wetness), given("snow_cover", w.snow_cover), given("ice", w.ice));
                 }
             }
             if (made) {
                 // (Begun where the view was, in the weather there.)
                 Json filled = args;
                 if (!args.contains("position")) {
                     filled["x"] = set.x;
                     filled["z"] = set.z;
                 }
                 if (!args.contains("preset")) {
                     const world::LocalWeather& w0 = set.weather;
                     for (const auto& [key, value] : {std::pair{"cloud_cover", w0.cloud_cover}, std::pair{"cloud_density", w0.cloud_density},
                                                      std::pair{"wind_direction_degrees", w0.wind_direction_degrees}, std::pair{"wind_speed", w0.wind_speed},
                                                      std::pair{"fog_density", w0.fog_density}, std::pair{"fog_height", w0.fog_height}, std::pair{"haze", w0.haze},
                                                      std::pair{"dust", w0.dust}, std::pair{"precipitation", w0.precipitation}, std::pair{"temperature", w0.temperature},
                                                      std::pair{"wetness", w0.wetness}, std::pair{"snow_cover", w0.snow_cover}, std::pair{"ice", w0.ice}})
                         filled[key] = value;
                 }
                 context.again_with(std::move(filled));
             } else {
                 Json filled = args;
                 filled["existing"] = true; // (the game's own goes with the game: none is made of it then)
                 context.again_with(std::move(filled));
             }
             if (to != state.scene.weather_zones) put_zones(state, context, std::move(to));
             return CommandResult::success(zone_json(state, set));
         }});

    add(registry,
        {"remove_weather_zone",
         "Takes a weather zone away (set_weather_zone) by `name`, or every one with `all` true. (To let one fade out, "
         "set its strength to 0 over_seconds first.) Undoable. Returns get_weather_zones's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties", {{"name", name_schema()}, {"all", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::WeatherZone> to;
             if (args.value("all", false)) {
                 if (args.contains("name")) return CommandResult::failure("give `name` or `all`, not both");
             } else {
                 if (!args.contains("name")) return CommandResult::failure("give the weather zone's `name` (or `all` true)");
                 const std::string name = args["name"].get<std::string>();
                 to = state.scene.weather_zones;
                 const auto at = find_named(to, name);
                 if (at == to.end()) return CommandResult::failure("there is no weather zone '" + name + "'");
                 to.erase(at);
             }
             if (to != state.scene.weather_zones) put_zones(state, context, std::move(to));
             return CommandResult::success(zones_report(state));
         }});

    add(registry,
        {"use_weather_zones",
         "Weather zones or one weather everywhere: `on` true has the scene's weather zones (set_weather_zone) there, "
         "seen from afar and walked into (as a scene starts); false has the scene's own weather (set_weather) the "
         "same everywhere, the zones kept, their ground going on, but none shown. `over_seconds` brings the change in "
         "over that long. For a game's settings too: a game save keeps it. Saved with the scene or world. Undoable. "
         "Returns get_weather_zones's report.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"on"}},
              {"properties", {{"on", {{"type", "boolean"}}}, {"over_seconds", number(0, 3600, "Bring the change in over this long. Default 0.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const bool everywhere = !args["on"].get<bool>(), before = state.scene.weather_everywhere;
             if (state.saves != nullptr) state.saves->drop_zones_on(); // a loaded game's gives way
             if (state.weather != nullptr) state.weather->transition_zones_on(args.value("over_seconds", 0.0));
             if (everywhere != before) {
                 state.scene.weather_everywhere = everywhere;
                 context.record(whole_change(
                     state, "weather everywhere", [&state, before] { state.scene.weather_everywhere = before; },
                     [&state, everywhere] { state.scene.weather_everywhere = everywhere; }));
             }
             return CommandResult::success(zones_report(state));
         }});

    add(registry,
        {"get_weather_zones",
         "The weather zones (set_weather_zone) in the order they were made: each one's place, radius, edge, strength, "
         "enabled, weather, its ground now (wetness, snow_cover, ice; null: not shown yet) and `view_in` (how much it "
         "has the view, 0 to 1). `name`: that one only. With them `count`, `most`, `view_in` (how many have the view) "
         "and `scene_has_weather` (false: set_weather first, or no zone shows), and `on` (false: the scene's weather is "
         "the same everywhere, use_weather_zones).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", {{"name", name_schema()}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             const std::string only = args.value("name", std::string());
             if (!only.empty() && find_named(state.scene.weather_zones, only) == state.scene.weather_zones.end()) {
                 return CommandResult::failure("there is no weather zone '" + only + "'");
             }
             return CommandResult::success(zones_report(state, only));
         }});
}

} // namespace giant::editor
