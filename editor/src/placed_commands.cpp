// What is picked among the placed things (placed_things.h), as commands: list_placed, select_placed,
// focus_placed, set_placed_markers. View state all, like select_entity. Making, changing and taking away
// is each kind's own commands.
#include "editor_commands.h"
#include "play_state.h"

#include "giant/core/assert.h"
#include "giant/core/math.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "placed things command could not be registered");
}

Json name_schema(const char* description) {
    return {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}, {"description", description}};
}

Json picked_json(const EditorState& state) {
    const std::optional<PlacedFound> found = picked_placed(state);
    if (!found) return nullptr;
    Json one{{"kind", found->kind->kind}, {"name", state.placed_pick->name}};
    if (state.placed_pick->part) one["part"] = *state.placed_pick->part;
    return one;
}

struct Asked {
    const PlacedKind* kind = nullptr;
    usize index = 0;
    std::string error;
};
Asked asked_for(const EditorState& state, const Json& args) {
    const std::string kind = args.value("kind", std::string());
    const std::string name = args.value("name", std::string());
    Asked a;
    a.kind = state.placed.find(kind);
    if (a.kind == nullptr) {
        a.error = "there is no kind '" + kind + "' (list_placed names them)";
        return a;
    }
    const std::optional<usize> index = PlacedThings::index_of(*a.kind, name);
    if (!index) {
        a.error = "there is no " + kind + " named '" + name + "'";
        return a;
    }
    a.index = *index;
    return a;
}

} // namespace

void register_placed_commands(ai::CommandRegistry& registry, EditorState& state) {
    add_engine_placed_kinds(state);

    add(registry,
        {"list_placed",
         "Things with a place in the world that are not entities (triggers, use points, look and echo zones, sounds, camera "
         "rigs, walking links, places, and what other systems add), as the Outliner groups them: each kind's name, title, "
         "group, how many there are, and the commands that change (`set`) and take away (`remove`) one. With `kind`, also "
         "the things of that kind: name, `at` (none: no place of its own) and `on`, `limit` (default 100) from `offset`. "
         "`picked`: the one the Details panel shows (null: none).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"kind", name_schema("A kind's name, to list its things.")},
                {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}},
                {"offset", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1 << 24}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             const std::string only = args.value("kind", std::string());
             if (!only.empty() && state.placed.find(only) == nullptr) return CommandResult::failure("there is no kind '" + only + "'");
             Json kinds = Json::array();
             for (const PlacedKind& k : state.placed.kinds()) {
                 if (!only.empty() && k.kind != only) continue;
                 Json one{{"kind", k.kind}, {"title", k.title}, {"group", k.group}, {"about", k.about}, {"count", k.count()}, {"listed", k.listed},
                          {"set", k.set}, {"remove", k.remove}};
                 if (!only.empty()) {
                     const usize offset = args.value("offset", usize{0});
                     const usize end = std::min(k.count(), offset + args.value("limit", usize{100}));
                     Json things = Json::array();
                     for (usize i = offset; i < end; ++i) {
                         const PlacedRow row = k.row(i);
                         things.push_back({{"name", row.name}, {"at", row.at ? Json::array({row.at->x, row.at->y, row.at->z}) : Json(nullptr)}, {"on", row.on}});
                     }
                     one["things"] = std::move(things);
                 }
                 kinds.push_back(std::move(one));
             }
             return CommandResult::success({{"kinds", std::move(kinds)}, {"picked", picked_json(state)}, {"markers", state.placed_markers}});
         }});

    add(registry,
        {"select_placed",
         "Picks a thing that is not an entity (list_placed: a trigger, a sound, a place...) by its `kind` and `name`: the "
         "Details panel shows its settings, the viewport its outline and handles. An entity picked is let go. `part`: the "
         "point of it that takes the handle (a walking link's 0 or 1, a road's points). With no `kind`, nothing is picked. "
         "View state: not undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"kind", name_schema("The kind's name (list_placed).")},
                {"name", name_schema("The thing's name.")},
                {"part", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1 << 24}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (!args.contains("kind")) {
                 if (args.contains("name") || args.contains("part")) return CommandResult::failure("give `kind` with `name`");
                 state.placed_pick.reset();
                 return CommandResult::success({{"picked", nullptr}});
             }
             const Asked a = asked_for(state, args);
             if (!a.error.empty()) return CommandResult::failure(a.error);
             std::optional<usize> part;
             if (args.contains("part")) {
                 part = args["part"].get<usize>();
                 const usize parts = a.kind->parts ? a.kind->parts(a.index).size() : 0;
                 if (*part >= parts) return CommandResult::failure("it has " + std::to_string(parts) + " parts");
             }
             state.selected = 0;
             state.placed_pick = PlacedPick{a.kind->kind, args["name"].get<std::string>(), part};
             return CommandResult::success({{"picked", picked_json(state)}});
         }});

    add(registry,
        {"focus_placed",
         "Moves the viewport camera to where all of a thing that is not an entity is seen (list_placed; the F key), keeping "
         "the direction it looks in. View state, like focus_entity. Refused while playing, and for one with no place.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"kind", "name"}},
              {"properties", {{"kind", name_schema("The kind's name (list_placed).")}, {"name", name_schema("The thing's name.")}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.play != nullptr && state.play->playing()) return CommandResult::failure("playing: the camera is the player's eyes");
             const Asked a = asked_for(state, args);
             if (!a.error.empty()) return CommandResult::failure(a.error);
             const std::optional<PlacedReach> reach = placed_reach(*a.kind, a.index);
             if (!reach) return CommandResult::failure("it has no place of its own");
             const Vec3 forward = rotate(quat_from_euler({state.camera.pitch_degrees, state.camera.yaw_degrees, 0.0f}), Vec3{0.0f, 0.0f, -1.0f});
             const double half_fov = static_cast<double>(degrees_to_radians(state.camera.vertical_fov_degrees)) * 0.5;
             const double back = reach->radius / std::max(std::sin(half_fov), 0.1) * 1.15 + 0.25;
             state.camera.position = reach->centre - DVec3{forward.x * back, forward.y * back, forward.z * back};
             return CommandResult::success({{"position", Json::array({state.camera.position.x, state.camera.position.y, state.camera.position.z})}});
         }});

    add(registry,
        {"set_placed_markers",
         "Shows or hides the viewport's markers of zones, sounds, places and other things that are not entities (the View "
         "menu's Markers). The picked one's outline shows either way. View state: not undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"on"}}, {"properties", {{"on", {{"type", "boolean"}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             state.placed_markers = args["on"].get<bool>();
             return CommandResult::success({{"on", state.placed_markers}});
         }});
}

} // namespace giant::editor
