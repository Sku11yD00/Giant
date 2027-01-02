// How a world runs, kept with it (world::RunSettings): set_run_settings, get_run_settings.
#include "editor_commands.h"
#include "far_ground.h"
#include "game_saves.h"
#include "scatter_placer.h"
#include "world_streaming.h"

#include "giant/core/assert.h"

#include <array>
#include <cmath>
#include <string>
#include <utility>

namespace giant::editor {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::RunSettings;

namespace {

struct Field {
    const char* name;
    double RunSettings::*of;
    double least, most;
};
constexpr std::array<Field, 4> k_fields{{
    {"autosave_seconds", &RunSettings::autosave_seconds, 0.0, world::k_max_autosave_seconds},
    {"load_radius", &RunSettings::load_radius, world::k_min_load_distance, world::k_max_load_distance},
    {"plant_radius", &RunSettings::plant_radius, world::k_min_plant_distance, world::k_max_plant_distance},
    {"far_radius", &RunSettings::far_radius, 0.0, world::k_max_far_distance},
}};

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "run command could not be registered");
}

// Where a field is in force, or null when that is not here.
double* in_force(EditorState& state, double RunSettings::*of) {
    if (of == &RunSettings::autosave_seconds) return state.saves != nullptr ? &state.saves->autosave_seconds : nullptr;
    if (of == &RunSettings::load_radius) return state.world != nullptr ? &state.world->settings.load_radius : nullptr;
    if (of == &RunSettings::plant_radius) return state.scatter != nullptr ? &state.scatter->radius : nullptr;
    return state.far_ground != nullptr ? &state.far_ground->settings.radius[1] : nullptr;
}

Json report(EditorState& state) {
    Json out = Json::object(), now = Json::object();
    for (const Field& f : k_fields) {
        out[f.name] = state.scene.run.*f.of;
        const double* is = in_force(state, f.of);
        now[f.name] = is != nullptr ? Json(*is) : Json(nullptr);
    }
    out["in_force"] = std::move(now);
    return out;
}

} // namespace

void follow_run_settings(EditorState& state) {
    const RunSettings& to = state.scene.run;
    if (to == state.run_followed) return;
    for (const Field& f : k_fields) {
        if (to.*f.of == state.run_followed.*f.of) continue;
        if (double* is = in_force(state, f.of)) *is = to.*f.of;
    }
    state.run_followed = to;
}

void register_run_commands(ai::CommandRegistry& registry, EditorState& state) {
    Json fields = Json::object();
    for (const Field& f : k_fields) fields[f.name] = {{"type", {"number", "null"}}, {"minimum", f.least}, {"maximum", f.most}};
    fields["autosave_seconds"]["description"] = "Seconds of play between two saves to the slot \"autosave\" (0: never; default 300).";
    fields["load_radius"]["description"] = "How far round the camera the world's things and detailed ground load, metres (default 1536).";
    fields["plant_radius"]["description"] = "How far plants and stones are placed one by one, metres (default 2048); simpler ones stand past it.";
    fields["far_radius"]["description"] = "How far the roughly drawn land goes on, metres (default 32768; never less than far_radius_1, 8192, nor than load_radius + 5800, is used).";
    add(registry, {"set_run_settings",
                              "How this world runs, kept with it and used by the finished game: how often the game saves itself while played, and how much of "
                              "the world is loaded round the camera. Only what is given changes; null puts a default back. What is given is in force at once, "
                              "over what set_autosave or set_world_streaming set for this session (undo puts the world's own back, not the session's). Undoable. Returns get_run_settings.",
                              Json{{"type", "object"}, {"additionalProperties", false}, {"properties", std::move(fields)}},
                   false, [&state](const Json& args, CommandContext& context) {
                      const RunSettings before = state.scene.run;
                      RunSettings after = before;
                      for (const Field& f : k_fields) {
                          if (!args.contains(f.name)) continue;
                          const Json& v = args[f.name];
                          const double to = v.is_null() ? RunSettings{}.*f.of : v.get<double>();
                          if (!std::isfinite(to) || to < f.least || to > f.most) return CommandResult::failure(std::string(f.name) + " is out of range");
                          after.*f.of = to;
                      }
                      const auto put = [&state](const RunSettings& to) {
                          state.scene.run = to;
                          follow_run_settings(state);
                      };
                      put(after);
                      // (Asked for by name: in force even where the world had the same and only this session another.)
                      for (const Field& f : k_fields) {
                          if (double* is = args.contains(f.name) ? in_force(state, f.of) : nullptr) *is = after.*f.of;
                      }
                      if (!(after == before)) context.record(whole_change(state, "run settings", [put, before] { put(before); }, [put, after] { put(after); }));
                      return CommandResult::success(report(state));
                  }});
    add(registry, {"get_run_settings",
                  "How this world runs: autosave_seconds, load_radius, plant_radius and far_radius as kept with it, and `in_force`, the same as they are "
                  "now (this session's own when set_autosave or set_world_streaming set another; null: not here).",
                  Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}}, true,
                  [&state](const Json&, CommandContext&) { return CommandResult::success(report(state)); }});
}

} // namespace giant::editor
