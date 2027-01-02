// Weather commands: the scene's weather (world/weather.h): clouds, wind,
// fog and haze over an atmosphere the sun shines through. Scene data
// (saved, undoable); a change can blend in over seconds (view only: the
// scene holds where it is going).
#include "editor_commands.h"
#include "game_saves.h"
#include "icicles.h"
#include "weather_lens.h"
#include "weather_state.h"

#include "giant/core/assert.h"
#include "giant/world/weather.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Weather;

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "weather command could not be registered");
}

Json weather_json(const Weather& w) {
    return {{"cloud_cover", w.cloud_cover},
            {"cloud_density", w.cloud_density},
            {"high_clouds", w.high_clouds},
            {"rainbow", w.rainbow},
            {"aurora", w.aurora},
            {"cloud_base", w.cloud_base},
            {"cloud_thickness", w.cloud_thickness},
            {"cloud_scale", w.cloud_scale},
            {"wind_direction_degrees", w.wind_direction_degrees},
            {"wind_speed", w.wind_speed},
            {"fog_density", w.fog_density},
            {"fog_height", w.fog_height},
            {"haze", w.haze},
            {"dust", w.dust},
            {"dust_color", {w.dust_color.x, w.dust_color.y, w.dust_color.z}},
            {"precipitation", w.precipitation},
            {"temperature", w.temperature},
            {"storms", w.storms},
            {"changes", w.changes},
            {"wetness", w.wetness},
            {"snow_cover", w.snow_cover},
            {"ice", w.ice},
            {"sea_ice", w.sea_ice},
            {"extreme_cold", w.extreme_cold},
            {"ground_level", w.ground_level}};
}

void record(EditorState& state, CommandContext& context, std::optional<Weather> before, std::optional<Weather> after) {
    context.record(whole_change(
        state, "weather", [&state, before] { state.scene.weather = before; }, [&state, after] { state.scene.weather = after; }));
}

} // namespace

void register_weather_commands(ai::CommandRegistry& registry, EditorState& state) {
    Json presets = Json::array();
    for (const std::string_view name : world::weather_preset_names()) presets.push_back(std::string(name));
    add(registry,
        {"set_weather",
         "Sets the scene's weather: an atmosphere the sun shines through (redder low in the sky and in "
         "haze), a layer of clouds that drifts on the wind and shades the ground, height fog, and rain or "
         "snow (by temperature) that wets the ground (darker, glossier, puddles) or covers what faces up, "
         "except where something above shelters it; the ground then wets, dries, snows over and thaws as "
         "time passes (wetness and snow_cover put it there; a preset's only start a new scene). Starts "
         "from `preset` if given, else the weather now (or the defaults), then sets the fields given. "
         "over_seconds blends the view from what shows now to the new weather (default 0: at once, and at "
         "once from no weather; the scene saves the new weather either way). A scene without weather keeps the flat sky colours of "
         "set_lighting. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"preset", {{"enum", presets}, {"description", "A weather to start from."}}},
                {"cloud_cover", number(0, 1, "0 clear to 1 overcast.")},
                {"cloud_density", number(0, 1, "How thick and dark the clouds are.")},
                {"high_clouds", number(0, 1, "Thin ice cloud far above the rest: long wisps.")},
                {"rainbow", number(0, 1, "How plain the rainbow is where rain falls in sunlight; 0: none.")},
                {"aurora", number(0, 1, "The northern lights at night: 0 none, faint and low in the north, to 1 overhead.")},
                {"cloud_base", number(100, 10000, "Metres above 0.")},
                {"cloud_thickness", number(100, 10000, "Metres from base to top.")},
                {"cloud_scale", number(0.25, 4, "The clouds' size (1: about 3 km across).")},
                {"wind_direction_degrees", number(-360, 360, "Where the wind blows to (0 north, 90 east).")},
                {"wind_speed", number(0, 200, "Metres a second.")},
                {"fog_density", number(0, 1, "Ground fog: 0.6 (the fog preset) hides things about 85 m away, 1 (dense) about 15 m.")},
                {"fog_height", number(1, 10000, "Metres: the fog thins by half each this much higher.")},
                {"haze", number(0, 10, "Fine dust and moisture in the air (paler sky, redder sun). Default 1.")},
                {"dust", number(0, 1, "Dust or sand blown through the air, in dust_color: 0.2 hides things about 2.5 km away, 0.5 about "
                                      "600 m, 1 about 150 m; the sun dims and reddens; in a wind over about 7 m/s it streams over the ground.")},
                {"dust_color", {{"type", "array"}, {"items", number(0, 1, "")}, {"minItems", 3}, {"maxItems", 3},
                                {"description", "The dust's colour, linear RGB 0 to 1. Default [0.72, 0.5, 0.29], sand. A preset leaves it as it is."}}},
                {"precipitation", number(0, 1, "How hard it rains or snows.")},
                {"temperature", number(-50, 50, "Degrees Celsius: snow at -1 and below, rain at 2 and above, "
                                                "sleet between; warm melts lying snow. Default 10.")},
                {"storms", number(0, 1, "Thunderstorms standing round the horizon (towers, anvils, rain "
                                        "shafts, lightning), out to 120 km at most (the 12 nearest): 0 none, 1 many. Default 0.")},
                {"changes", number(0, 1, "How much the weather changes on its own: 0 it stays as set; above, "
                                         "it wanders from these values in spells of about 2 hours "
                                         "(clearer, cloudier, rain, storms; snow when cold) and back, small "
                                         "swings low; at 1 up to four steps wetter (fair to storm) or two drier. Default 0.")},
                {"weather_seconds", number(0, 1e9, "Puts the weather's clock here (a changing weather's spells "
                                                   "and the storms' lives and lightning follow it), to jump "
                                                   "ahead. View state (game saves keep it): given alone it "
                                                   "changes nothing else and is not an undo step.")},
                {"wetness", number(0, 1, "How wet the ground is, now and as the scene starts (then it wets and dries "
                                         "with the weather).")},
                {"snow_cover", number(0, 1, "How much snow lies, now and as the scene starts (then it falls and "
                                            "melts with the weather).")},
                {"ice", number(0, 1, "How much still water is frozen over, now and as the scene starts (then it "
                                     "freezes below 0 degrees and thaws above).")},
                {"sea_ice", number(0, 1, "How much of the sea is ice, now and as the scene starts: 0 open, floes "
                                         "with open leads between, 1 closed (then it freezes below -1.8 degrees, "
                                         "a third as fast as still water, and thaws above; wind keeps leads open). "
                                         "It puts the waves down.")},
                {"extreme_cold", number(0, 1, "A deep freeze over whatever weather it is: 1 on, 0 off (default). "
                                              "The air at -35 degrees or below: snow, never rain; sea smoke over open "
                                              "water; ponds frozen over in under a minute, the sea in about "
                                              "three. A preset leaves it as it is; turned off, the ice thaws only as the weather lets it.")},
                {"advance_seconds", number(0, 30 * 86400, "Runs the ground on this long under the weather given "
                                                       "(wetting and drying, snow, ice, rinsing, spots, frost), "
                                                       "at once, held as it is (a changing weather's drift and "
                                                       "storms are not followed): to see what hours or days of it "
                                                       "leave. Given alone (or with rinsed, spotted, frost only): "
                                                       "view state, no undo step.")},
                {"rinsed", number(0, 1, "What stands in the open, now: how much rain has rinsed off its dust and "
                                        "grease (glass's wear follows it). Then rain rinses and dry days dirty it "
                                        "again by themselves.")},
                {"spotted", number(0, 1, "What stands in the open, now: the water spots drops left as they dried "
                                         "(on glass). Then drying lays them and rain rinses them by itself.")},
                {"frost", number(0, 1, "What stands in the open, now: frost on it (on glass). Then it grows below 0 "
                                       "degrees and melts above by itself.")},
                {"ground_level", number(-10000, 10000, "Metres above 0 the weather stands on: its clouds, storms, fog and "
                                                       "snow in the air are measured up from here (a map on a "
                                                       "mountain pass at 2000 m: 2000). Default 0.")},
                {"over_seconds", number(0, 3600, "Blend the view into it over this long. Default 0.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             if (args.size() == 1 && args.contains("weather_seconds")) { // the clock alone: view state
                 if (state.weather == nullptr) return CommandResult::failure("no weather view");
                 state.weather->set_time(args["weather_seconds"].get<double>());
                 return CommandResult::success({{"weather_seconds", state.weather->time()}});
             }
             // What the weather left (and running it on) alone: view state too, as the ground is (game
             // saves keep it): no undo step, a blend in progress and a loaded game's weather left be.
             const auto left_alone = [&] {
                 for (const auto& [key, value] : args.items()) {
                     if (key != "rinsed" && key != "spotted" && key != "frost" && key != "advance_seconds") return false;
                 }
                 return !args.empty();
             };
             if (left_alone()) {
                 if (state.weather == nullptr || !state.weather->ground_on() || !state.weather->shown())
                     return CommandResult::failure("no weather shown yet: set one first");
                 world::Ground g = state.weather->ground();
                 if (args.contains("rinsed")) g.rinsed = args["rinsed"].get<float>();
                 if (args.contains("spotted")) g.spotted = args["spotted"].get<float>();
                 if (args.contains("frost")) g.frost = args["frost"].get<float>();
                 // (Run on under the weather shown now, held as it is: a changing one's drift and the storms'
                 // rain over that time are not followed.)
                 if (args.contains("advance_seconds"))
                     g = world::weather_ground(g, *state.weather->shown(), args["advance_seconds"].get<double>());
                 state.weather->set_ground(g);
                 const world::Ground now = state.weather->ground();
                 return CommandResult::success({{"ground", {{"wetness", now.wetness}, {"snow_cover", now.snow_cover}, {"ice", now.ice},
                                                            {"rinsed", now.rinsed}, {"spotted", now.spotted}, {"frost", now.frost}}}});
             }
             Weather w = state.scene.weather.value_or(Weather{});
             if (args.contains("preset")) {
                 const std::optional<Weather> p = world::weather_preset(args["preset"].get<std::string>());
                 if (!p) return CommandResult::failure("no such preset");
                 const float ground_level = w.ground_level; // (the map's, not the preset's)
                 const Vec3 dust_color = w.dust_color; // (the land's)
                 const float extreme_cold = w.extreme_cold; // (a switch over any weather: it stays as it was put)
                 w = *p;
                 w.ground_level = ground_level;
                 w.extreme_cold = extreme_cold;
                 w.dust_color = dust_color;
             }
             const auto field = [&args](const char* key, float& out) { out = args.value(key, out); };
             field("cloud_cover", w.cloud_cover);
             field("cloud_density", w.cloud_density);
             field("high_clouds", w.high_clouds);
             field("rainbow", w.rainbow);
             field("aurora", w.aurora);
             field("cloud_base", w.cloud_base);
             field("cloud_thickness", w.cloud_thickness);
             field("cloud_scale", w.cloud_scale);
             field("wind_direction_degrees", w.wind_direction_degrees);
             field("wind_speed", w.wind_speed);
             field("fog_density", w.fog_density);
             field("fog_height", w.fog_height);
             field("haze", w.haze);
             field("dust", w.dust);
             if (args.contains("dust_color")) {
                 const Json& c = args["dust_color"];
                 w.dust_color = {c[0].get<float>(), c[1].get<float>(), c[2].get<float>()};
             }
             field("precipitation", w.precipitation);
             field("temperature", w.temperature);
             field("storms", w.storms);
             field("changes", w.changes);
             field("wetness", w.wetness);
             field("snow_cover", w.snow_cover);
             field("ice", w.ice);
             field("sea_ice", w.sea_ice);
             field("extreme_cold", w.extreme_cold);
             field("ground_level", w.ground_level);
             if (const auto bad = world::check_weather(w)) return CommandResult::failure(*bad);
             const std::optional<Weather> before = state.scene.weather;
             state.scene.weather = w;
             if (state.saves != nullptr) state.saves->drop_weather(); // a loaded game's gives way
             if (state.weather != nullptr) {
                 state.weather->transition(args.value("over_seconds", 0.0));
                 if (args.contains("weather_seconds")) state.weather->set_time(args["weather_seconds"].get<double>());
                 // The ground's start values given: the ground is there now
                 // (a preset's alone only say how a new scene starts).
                 // Only the values given: the other stays where the
                 // weather has taken it (or, with no ground yet, starts at
                 // the new weather's start value).
                 const bool weathered = args.contains("rinsed") || args.contains("spotted") || args.contains("frost");
                 if (args.contains("wetness") || args.contains("snow_cover") || args.contains("ice") ||
                     args.contains("sea_ice") || weathered) {
                     world::Ground g = state.weather->ground_on() ? state.weather->scene_ground()
                                                                  : world::Ground{w.wetness, w.snow_cover, w.ice, w.sea_ice};
                     if (args.contains("wetness")) g.wetness = w.wetness;
                     if (args.contains("snow_cover")) g.snow_cover = w.snow_cover;
                     if (args.contains("ice")) g.ice = w.ice;
                     if (args.contains("sea_ice")) g.sea_ice = w.sea_ice;
                     if (args.contains("rinsed")) g.rinsed = args["rinsed"].get<float>();
                     if (args.contains("spotted")) g.spotted = args["spotted"].get<float>();
                     if (args.contains("frost")) g.frost = args["frost"].get<float>();
                     state.weather->set_ground(g);
                 }
                 if (args.contains("advance_seconds")) {
                     // (From no ground yet: the weather's start values, then run on under it, held as it is.)
                     const world::Ground from = state.weather->ground_on() ? state.weather->scene_ground()
                                                                           : world::Ground{w.wetness, w.snow_cover, w.ice, w.sea_ice};
                     state.weather->set_ground(world::weather_ground(from, w, args["advance_seconds"].get<double>()));
                 }
             }
             record(state, context, before, w);
             return CommandResult::success({{"weather", weather_json(w)}});
         }});
    add(registry,
        {"clear_weather",
         "Removes the scene's weather: the flat sky colours of set_lighting again, no clouds or fog. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         false,
         [&state](const Json&, CommandContext& context) {
             const bool overridden = state.saves != nullptr && state.saves->weather() != nullptr;
             if (state.saves != nullptr) state.saves->drop_weather(); // a loaded game's gives way
             if (!state.scene.weather) {
                 if (overridden) return CommandResult::success({{"weather", nullptr}});
                 return CommandResult::failure("the scene has no weather");
             }
             const std::optional<Weather> before = state.scene.weather;
             state.scene.weather.reset();
             record(state, context, before, std::nullopt);
             return CommandResult::success({{"weather", nullptr}});
         }});
    add(registry,
        {"set_weather_lens",
         "How much of the weather gets on the camera's lens: `amount` 0 (none, as a scene starts) to 1. Rain leaves drops "
         "that sit, run down and dry, more the more the camera looks up into it; none under a roof, and coming up out of "
         "water it streams. Below -3 degrees frost grows in from the picture's edges over a minute or two, further in a "
         "blizzard, and melts indoors. The view's alone: nothing in the world changes. Saved with the scene or world. "
         "Undoable. get_weather's on_lens says it and what is on the lens now.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"amount"}},
              {"properties", {{"amount", number(0, 1, "How much of it, 0 to 1.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const float amount = args["amount"].get<float>(), before = state.scene.weather_on_lens;
             if (amount != before) {
                 state.scene.weather_on_lens = amount;
                 context.record(whole_change(
                     state, "weather on the lens", [&state, before] { state.scene.weather_on_lens = before; },
                     [&state, amount] { state.scene.weather_on_lens = amount; }));
             }
             return CommandResult::success({{"amount", amount}});
         }});
    add(registry,
        {"set_icicles",
         "Icicles under roofs, balconies, decks and whatever else overhangs near the camera: they grow by themselves while "
         "snow lies and it is below freezing, and melt with it. `amount` 0 (none) to 1 (full length, as a scene starts). "
         "Saved with the scene or world. Undoable. get_weather's icicles says it and how many hang now.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"amount"}},
              {"properties", {{"amount", number(0, 1, "How much of their length, 0 to 1.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const float amount = args["amount"].get<float>(), before = state.scene.icicles;
             if (amount != before) {
                 state.scene.icicles = amount;
                 context.record(whole_change(
                     state, "icicles", [&state, before] { state.scene.icicles = before; }, [&state, amount] { state.scene.icicles = amount; }));
             }
             return CommandResult::success({{"amount", amount}});
         }});
    add(registry,
        {"get_weather",
         "The scene's weather (null: none, the flat sky), what the view shows now (mid-blend it differs), "
         "how far a blend has come (1: done), what is falling (rain, snow), the ground now (wetness, "
         "snow_cover, ice, sea_ice), air_temperature (extreme_cold in it) and sea_smoke (0 to 1), the wind near the ground that swaying materials move in (velocity m/s, speed, gustiness 0 to 1: half the clouds' wind, gustier the harder it blows), the thunderstorms nearest the camera (x, z, distance, radius, base, top, anvil metres, strength 0 to 1), how hard one overhead rains (storm_rain), a changing weather's state (changing: seconds on the weather's clock, level now and home level on the ladder 0 clear, 1 fair, 2 cloudy, 3 overcast, 4 rain, 5 storm, spell seconds), the presets, and what the last frame drew (sky: the sky, clouds, their shadows, "
         "falling rain or snow, wet or snowy surfaces, the cover map), and on_lens: how much of it gets on the camera's lens (amount, set_weather_lens), how wet and frosted it is now (0 to 1) and whether the last frame drew it.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             Json out;
             out["weather"] = state.scene.weather ? weather_json(*state.scene.weather) : Json(nullptr);
             Json presets_out = Json::array();
             for (const std::string_view name : world::weather_preset_names()) presets_out.push_back(std::string(name));
             out["presets"] = std::move(presets_out);
             const std::optional<Weather>& now =
                 state.weather != nullptr && state.weather->shown() ? state.weather->shown() : state.scene.weather;
             if (now) {
                 const world::Falling f = world::falling(*now);
                 out["falling"] = {{"rain", f.rain}, {"snow", f.snow}};
             }
             if (state.weather != nullptr) {
                 out["shown"] = state.weather->shown() ? weather_json(*state.weather->shown()) : Json(nullptr);
                 out["progress"] = state.weather->progress();
                 out["storm_rain"] = state.weather->storm_rain();
                 if (const auto& base = state.weather->unchanged()) {
                     const float c = std::clamp(base->changes, 0.0f, 1.0f);
                     const world::Weather wandered = world::changing_weather(*base, state.weather->time());
                     out["changing"] = {
                         {"seconds", state.weather->time()},
                         {"home_level", world::weather_level(*base)},
                         {"level", world::weather_level(wandered)},
                         {"spell_seconds", c > 0.0f ? world::k_spell : 0.0}};
                 }
                 const DVec3 o = state.weather->cloud_offset();
                 out["cloud_offset"] = {o.x, o.z};
                 const world::Ground g = state.weather->ground();
                 out["ground"] = {{"wetness", g.wetness}, {"snow_cover", g.snow_cover}, {"ice", g.ice}, {"sea_ice", g.sea_ice},
                                  {"rinsed", g.rinsed}, {"spotted", g.spotted}, {"frost", g.frost}};
                 if (state.weather->shown()) {
                     out["air_temperature"] = world::air_temperature(*state.weather->shown());
                     out["sea_smoke"] = world::sea_smoke(*state.weather->shown());
                 }
                 const WindState wind = state.weather->wind();
                 out["wind"] = {{"velocity", {wind.velocity.x, wind.velocity.y, wind.velocity.z}},
                                {"speed", length(wind.velocity)},
                                {"gustiness", wind.gustiness}};
                 // The thunderstorms nearest the camera now (as the sky draws them).
                 Json storms = Json::array();
                 if (state.weather->shown()) {
                     std::array<world::StormCell, world::k_storm_cells> cells{};
                     const std::size_t n =
                         world::storm_cells(*state.weather->shown(), state.camera.position.x, state.camera.position.z,
                                            state.weather->storm_offset(), state.weather->time(), cells);
                     for (std::size_t i = 0; i < n; ++i) {
                         const world::StormCell& c = cells[i];
                         storms.push_back({{"x", c.x},
                                           {"z", c.z},
                                           {"distance", std::hypot(c.x - state.camera.position.x,
                                                                   c.z - state.camera.position.z)},
                                           {"radius", c.radius},
                                           {"base", c.base},
                                           {"top", c.top},
                                           {"anvil", c.anvil},
                                           {"strength", c.strength},
                                           {"flash", c.flash},
                                           {"ground_flash", c.ground_flash}});
                     }
                 }
                 out["storms"] = std::move(storms);
             }
             // The bolt the last frame drew (after the safety limit), for cameras and probes.
             if (state.bolt_light > 0.0f) {
                 out["bolt"] = {{"top", {state.bolt_top.x, state.bolt_top.y, state.bolt_top.z}},
                                {"foot", {state.bolt_foot.x, state.bolt_foot.y, state.bolt_foot.z}},
                                {"light", state.bolt_light}};
             } else {
                 out["bolt"] = nullptr;
             }
             const render::RenderStats& s = state.scene_stats;
             out["sky"] = {{"on", s.sky},
                           {"clouds", s.clouds},
                           {"cloud_shadows", s.cloud_shadows},
                           {"lightning", s.lightning},
                           {"falling", s.falling},
                           {"wet_surfaces", s.wet_surfaces},
                           {"weather_cover", s.weather_cover}};
             out["on_lens"] = {{"amount", state.scene.weather_on_lens},
                               {"wet", state.weather_lens != nullptr ? state.weather_lens->wet() : 0.0f},
                               {"frost", state.weather_lens != nullptr ? state.weather_lens->frost() : 0.0f},
                               {"drawn", s.lens}};
             const Icicles::Stats hanging = state.icicles != nullptr ? state.icicles->stats() : Icicles::Stats{};
             out["icicles"] = {{"amount", state.scene.icicles}, {"hanging", hanging.icicles}, {"tiles", hanging.tiles}, {"rays", hanging.rays}};
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
