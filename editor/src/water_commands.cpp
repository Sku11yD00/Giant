// Water commands: lakes, rivers and the sea (world/water.h). Scene data
// (saved with the scene and the world's world.json, undoable).
#include "editor_commands.h"
#include "giant_waves.h"
#include "water_place.h"
#include "water_wake.h"
#include "physics_state.h"

#include "giant/core/assert.h"
#include "giant/world/hydrology.h"
#include "giant/world/water.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::Water;
using Waters = std::vector<Water>;

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}
Json triple(double minimum, double maximum, const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}}},
            {"minItems", 3},
            {"maxItems", 3},
            {"description", description}};
}

Json properties() {
    const double h = world::k_max_terrain_height;
    return {
        {"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}},
        {"kind", {{"enum", {"lake", "river", "sea"}},
                  {"description", "lake: a level inside its outline; river: a strip down its path; sea: a level "
                                  "everywhere (the shore is where the ground rises over it)."}}},
        {"level", number(-h, h, "Lake and sea: the surface's height, metres.")},
        {"outline", {{"type", "array"},
                     {"minItems", 3},
                     {"maxItems", world::k_max_water_points},
                     {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}}},
                     {"description", "Lake: its shore, [x, z] metres in order (the water is inside)."}}},
        {"path", {{"type", "array"},
                  {"minItems", 2},
                  {"maxItems", world::k_max_water_points},
                  {"items", {{"type", "object"},
                             {"additionalProperties", false},
                             {"required", {"x", "z", "width", "level"}},
                             {"properties", {{"x", {{"type", "number"}}},
                                             {"z", {{"type", "number"}}},
                                             {"width", number(0.5, 2000, "Metres across here.")},
                                             {"level", number(-h, h, "The surface's height here.")}}}}},
                  {"description", "River: down its middle, upstream first."}}},
        {"flow", number(0, 20, "River: metres a second downstream (default 1).")},
        {"color", triple(0, 1, "What it scatters back: its colour seen deep, linear RGB.")},
        {"absorption", triple(0, 10, "Light lost a metre through it, per channel (default clear water 0.45, 0.09, 0.065).")},
        {"turbidity", number(0, 1, "0 clear to 1 muddy (default 0.1).")},
        {"waves", number(0, 4, "0 still to 4: how high the wind raises its waves, and the sea's swell (default 1).")},
        {"litter", number(0, 1, "Lake and river: leaves and twigs afloat on it, carried down a river, at rest on a lake: 0 none, 1 as under trees in autumn (default 0.3).")},
        {"lilies", number(0, 1, "Lake: how much of its shallows (0.1 to 2 m deep) lily pads cover, in rafts: 0 none (default) to 1.")},
        {"fish", number(0, 1, "How many schools of small fish live in it, where it is deep and slow enough: 0 none to 1 (default 0.5). They dart off from who wades in.")},
        {"plankton", number(0, 1, "Glows blue by night where it is stirred (breakers, wakes, someone wading): 0 not (default) to 1 strongly.")},
        {"tide", number(0, world::k_most_tide, "Sea: metres between low and high water at a spring tide, its level the middle (0 none, default; 1 to 3 usual, 12 the Bay of Fundy). Follows the scene's clock and its moon (set_clock): high about every 12 h 25 min.")},
        {"visible", {{"type", "boolean"}, {"description", "Hidden: not there (not drawn, nothing floats)."}}},
        {"bed_depth", number(0, world::k_most_water_bed,
                             "Lake and river: metres of water at the deepest in the bed the editor digs for it, with banks that hold "
                             "it, and digs again whenever it is changed (the ground it lay in put back). 0 (as created): the ground "
                             "is left alone, a bed dug before too. Not a recipe river's.")},
    };
}

Json water_json(const Water& w) {
    Json j = {{"name", w.name},
              {"kind", std::string(world::water_kind_name(w.kind))},
              {"level", w.level},
              {"flow", w.flow},
              {"color", Json::array({w.color.x, w.color.y, w.color.z})},
              {"absorption", Json::array({w.absorption.x, w.absorption.y, w.absorption.z})},
              {"turbidity", w.turbidity},
              {"waves", w.waves},
              {"litter", w.litter},
              {"lilies", w.lilies},
              {"plankton", w.plankton},
              {"tide", w.tide},
              {"giant_waves", w.giants.size()},
              {"fish", w.fish},
              {"visible", w.visible},
              {"bed_depth", w.bed_depth}};
    if (w.from_recipe) j["from_recipe"] = true; // (made by the ground recipe's rivers: made again when it changes)
    Json outline = Json::array();
    for (const world::WaterPoint& p : w.outline) outline.push_back(Json::array({p.x, p.z}));
    j["outline"] = std::move(outline);
    Json path = Json::array();
    for (const world::RiverPoint& p : w.path) {
        path.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}, {"level", p.level}});
    }
    j["path"] = std::move(path);
    double x0, z0, x1, z1;
    if (world::water_bounds(w, x0, z0, x1, z1)) j["bounds"] = {{"from", {x0, z0}}, {"to", {x1, z1}}};
    return j;
}

Vec3 vec(const Json& v) { return {v[0].get<float>(), v[1].get<float>(), v[2].get<float>()}; }

// Sets the fields given (outline and path replace the lists); a kind
// changed drops the other kind's points unless given.
std::string apply_water(const Json& args, Water& w) {
    const world::WaterKind was_kind = w.kind;
    if (args.contains("kind")) {
        const auto kind = world::water_kind_from_name(args["kind"].get<std::string>());
        if (!kind) return "kind must be lake, river or sea";
        if (*kind != w.kind) {
            if (*kind != world::WaterKind::lake) w.outline.clear();
            if (*kind != world::WaterKind::river) w.path.clear();
        }
        w.kind = *kind;
    }
    if (w.kind != world::WaterKind::sea) w.giants.clear(); // (they are a sea's)
    if (args.contains("name")) w.name = args["name"].get<std::string>();
    w.level = args.value("level", w.level);
    w.flow = args.value("flow", w.flow);
    if (args.contains("color")) w.color = vec(args["color"]);
    if (args.contains("absorption")) w.absorption = vec(args["absorption"]);
    w.turbidity = args.value("turbidity", w.turbidity);
    w.waves = args.value("waves", w.waves);
    w.litter = args.value("litter", w.litter);
    w.lilies = args.value("lilies", w.lilies);
    w.plankton = args.value("plankton", w.plankton);
    w.tide = args.value("tide", w.tide);
    w.fish = args.value("fish", w.fish);
    w.visible = args.value("visible", w.visible);
    w.bed_depth = args.value("bed_depth", w.bed_depth);
    if (args.contains("outline")) {
        w.outline.clear();
        for (const Json& p : args["outline"]) w.outline.push_back({p[0].get<double>(), p[1].get<double>()});
    }
    if (args.contains("path")) {
        w.path.clear();
        for (const Json& p : args["path"]) {
            w.path.push_back({p["x"].get<double>(), p["z"].get<double>(), p["width"].get<float>(), p["level"].get<float>()});
        }
    }
    if (const auto bad = world::check_water(w)) return *bad;
    // (only when the outline or kind is set, so a lake saved with a bad shore can still be changed)
    if (args.contains("outline") || w.kind != was_kind) {
        if (const auto bad = world::check_lake_shore(w)) return *bad;
    }
    return {};
}

// A body made a sea while there is one: refused (one level everywhere the ground is under it; two
// would disagree). A sea already (a scene file may hold two): changed freely.
std::string second_sea(const Waters& waters, const Water& w, const std::string& was, bool was_sea) {
    if (w.kind != world::WaterKind::sea || was_sea) return {};
    for (const Water& o : waters) {
        if (o.kind == world::WaterKind::sea && o.name != was) {
            return "there is a sea already (\"" + o.name + "\"): a scene has one sea, set_water changes its level";
        }
    }
    return {};
}

void record(EditorState& state, CommandContext& context, Waters before, Waters after) {
    context.record(scene_change(
        state, [&state, before = std::move(before)] { state.scene.water = before; },
        [&state, after = std::move(after)] { state.scene.water = after; }));
}

Water* find(Waters& waters, const std::string& name) {
    const auto it = std::find_if(waters.begin(), waters.end(), [&](const Water& w) { return w.name == name; });
    return it == waters.end() ? nullptr : &*it;
}

Json get_schema() {
    Json point = {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2}};
    Json points = {{"type", "array"}, {"maxItems", 4096}, {"items", point}};
    Json props = Json::object();
    props["points"] = points;
    return {{"type", "object"}, {"additionalProperties", false}, {"properties", props}};
}

// The loaded ground within `radius` metres of (x, z) (whole tiles; the
// radius kept to 1024 samples, so a call stays near a second), or none
// where there is no ground under (x, z) itself.
std::optional<world::HydroGrid> ground_round(const world::Terrain& terrain, double x, double z, double& radius,
                                             usize& seed) {
    radius = std::min(radius, 1024.0 * terrain.spacing());
    const world::CellCoord at = terrain.tile_of(x, z);
    if (terrain.find(at) == nullptr) return std::nullopt;
    world::HydroGrid grid = world::hydro_grid(terrain, terrain.tile_of(x - radius, z - radius),
                                              terrain.tile_of(x + radius, z + radius));
    const auto s = grid.sample_at(x, z);
    if (!s || std::isnan(grid.heights[*s])) return std::nullopt;
    seed = *s;
    return grid;
}

Json name_schema() { return {{"type", "string"}, {"minLength", 1}, {"maxLength", 240}}; }

// Adds `made` as one undoable change (all or nothing).
CommandResult add_waters(EditorState& state, CommandContext& context, std::vector<Water> made, Json out) {
    Waters& waters = state.scene.water;
    if (waters.size() + made.size() > world::k_max_waters) {
        return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_waters) +
                                      " bodies of water");
    }
    for (const Water& w : made) {
        if (find(waters, w.name) != nullptr) {
            return CommandResult::failure("there is water named \"" + w.name + "\" already");
        }
        if (const auto bad = world::check_water(w)) return CommandResult::failure(w.name + ": " + *bad);
        if (const auto bad = world::check_lake_shore(w)) return CommandResult::failure(w.name + ": " + *bad);
    }
    Waters before = waters;
    Json list = Json::array();
    for (Water& w : made) {
        list.push_back(water_json(w));
        waters.push_back(std::move(w));
    }
    record(state, context, std::move(before), waters);
    out["water"] = std::move(list);
    return CommandResult::success(std::move(out));
}

Json sample_point(const world::HydroGrid& grid, usize s) {
    return {{"x", grid.origin_x + static_cast<double>(s % grid.width) * grid.spacing},
            {"z", grid.origin_z + static_cast<double>(s / grid.width) * grid.spacing}};
}

// A basin a river crosses is a lake if it covers this much and is this deep
// (less is a puddle in the bed, which the river's own depth covers).
constexpr double k_least_lake_area = 100.0; // square metres
constexpr float k_least_lake_depth = 0.25f; // metres

// Commands that change the water work on it as it is saved: a lake the
// stirred water left while simulating (PhysicsState::leave_water) is out
// of the way while one runs, so undoing or redoing it never makes that
// lake the scene's own.
void add(ai::CommandRegistry& registry, EditorState& state, ai::CommandDesc desc) {
    if (!desc.read_only) {
        desc.run = [&state, run = std::move(desc.run)](const Json& args, CommandContext& context) {
            const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
            return run(args, context);
        };
    }
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "water command could not be registered");
}

} // namespace

// Live water in the editor: its settings and what it is doing now.
Json live_water_json(const WaterWake& wake) {
    const WaterWake::Settings& s = wake.settings();
    Json j = {{"on", s.on && s.live_edits},
              {"edit_pull", s.edit_pull},
              {"edit_speed", s.edit_speed},
              {"moving", wake.editing()},
              {"still_for", wake.editing() ? wake.still_for() : 0.0},
              {"ready_to_bake", wake.ready_to_bake()},
              {"woken", wake.edit_wakes()},
              {"baked", wake.bakes()}};
    if (const auto c = wake.editing() ? wake.cut() : std::nullopt) j["window"] = {c->x0, c->z0, c->x1, c->z1};
    return j;
}

void register_water_commands(ai::CommandRegistry& registry, EditorState& state) {
    const auto shaping = std::make_shared<WaterShaping>(state);
    register_water_place_commands(registry, state, shaping);
    register_giant_wave_commands(registry, state);
    add(registry, state,
        {"create_water",
         "Adds a body of water: a lake (`level` inside its `outline`), a river (a strip down its `path`, "
         "its width and level given at each point, flowing `flow` m/s from the first point on) or the sea "
         "(`level` everywhere; the shore is where the ground rises over it). Making water moves no ground unless given a `bed_depth` (stomped water that runs fast cuts its bed, simulating): "
         "carve its bed with sculpt_terrain, or let place_water put it down with its bed. Simulating, dynamic entities lighter than the water they "
         "displace (1000 kg a cubic metre) float, heavier ones sink, one of the default mass (made at "
         "water's density) hangs, and a river carries them; the player wades, then swims. `color`, "
         "`absorption`, `turbidity` and `waves` set how it looks. Saved with the scene or the world. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name", "kind"}},
              {"properties", properties()}},
         false,
         [&state, shaping](const Json& args, CommandContext& context) {
             Waters& waters = state.scene.water;
             if (waters.size() >= world::k_max_waters) {
                 return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_waters) +
                                               " bodies of water");
             }
             const std::string name = args["name"].get<std::string>();
             if (find(waters, name) != nullptr) {
                 return CommandResult::failure("there is water named \"" + name + "\" already: set_water changes it");
             }
             Water w;
             if (std::string bad = apply_water(args, w); !bad.empty()) return CommandResult::failure(bad);
             if (std::string bad = second_sea(waters, w, {}, false); !bad.empty()) return CommandResult::failure(bad);
             shaping->begin(context, name);
             if (const auto bad = shaping->finish(context, w)) return CommandResult::failure(*bad);
             return CommandResult::success(water_json(w));
         }});

    Json set_props = properties();
    set_props["new_name"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
    add(registry, state,
        {"set_water",
         "Changes a body of water (by name): only the fields given (outline and path replace the lists; a "
         "new kind drops the old kind's points; new_name renames it). Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"name"}}, {"properties", set_props}},
         false,
         [&state, shaping](const Json& args, CommandContext& context) {
             Waters& waters = state.scene.water;
             const std::string name = args["name"].get<std::string>();
             Water* w = find(waters, name);
             if (w == nullptr) return CommandResult::failure("no water named \"" + name + "\"");
             Water changed = *w;
             Json fields = args;
             fields.erase("name");
             if (args.contains("new_name")) {
                 const std::string renamed = args["new_name"].get<std::string>();
                 if (renamed != name && find(waters, renamed) != nullptr) {
                     return CommandResult::failure("there is water named \"" + renamed + "\" already");
                 }
                 fields["name"] = renamed;
                 fields.erase("new_name");
             }
             if (std::string bad = apply_water(fields, changed); !bad.empty()) return CommandResult::failure(bad);
             if (std::string bad = second_sea(waters, changed, name, w->kind == world::WaterKind::sea); !bad.empty()) return CommandResult::failure(bad);
             shaping->begin(context, name);
             if (const auto bad = shaping->finish(context, changed)) return CommandResult::failure(*bad);
             return CommandResult::success(water_json(changed));
         }});

    add(registry, state,
        {"remove_water",
         "Removes a body of water (by name), and fills the bed the editor dug for it (`bed_depth`). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name"}},
              {"properties", {{"name", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}}}}},
         false,
         [&state, shaping](const Json& args, CommandContext& context) {
             Waters& waters = state.scene.water;
             const std::string name = args["name"].get<std::string>();
             if (find(waters, name) == nullptr) return CommandResult::failure("no water named \"" + name + "\"");
             shaping->begin(context, name);
             if (const auto bad = shaping->finish(context, std::nullopt)) return CommandResult::failure(*bad);
             return CommandResult::success({{"removed", name}});
         }});

    add(registry, state,
        {"fill_basin",
         "Makes a lake that fills the basin the ground holds at (x, z), following the ground: its shore "
         "is where the ground at (x, z)'s side rises over `level` (by default the height the basin spills "
         "at, so it is full; a level over that is lowered to it). Looks at the loaded ground within "
         "`radius` metres (default 256, at most 1024 samples: about a second). Returns the lake, where "
         "and at what height it spills (`spill`, null where it would run off past the radius), how much "
         "it holds full (`capacity`) and at its level (`volume`), cubic metres, and the `radius` used. "
         "Refused where water runs off (no basin). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "x", "z"}},
              {"properties",
               {{"name", name_schema()},
                {"x", {{"type", "number"}}},
                {"z", {{"type", "number"}}},
                {"level", number(-world::k_max_terrain_height, world::k_max_terrain_height,
                                 "The surface's height (at most where the basin spills).")},
                {"radius", number(16, 1024, "Metres of ground round (x, z) to look at (default 256).")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const double x = args["x"].get<double>(), z = args["z"].get<double>();
             double radius = args.value("radius", 256.0);
             usize seed = 0;
             const auto grid = ground_round(state.scene.terrain, x, z, radius, seed);
             if (!grid) return CommandResult::failure("no ground at (x, z)");
             const auto curve = world::basin_curve(*grid, seed);
             if (!curve || curve->capacity() <= 0.0) {
                 return CommandResult::failure("no basin at (x, z): water runs off from there");
             }
             const float level = std::min(args.value("level", curve->spill_level()), curve->spill_level());
             if (!(level > curve->levels.front())) return CommandResult::failure("the level is under the ground at (x, z)");
             Water lake;
             lake.name = args["name"].get<std::string>();
             lake.kind = world::WaterKind::lake;
             lake.level = level;
             lake.outline = world::basin_outline(*grid, {seed, level}, 0.5 * grid->spacing);
             if (lake.outline.size() < 3) return CommandResult::failure("no shore could be drawn for that basin");
             Json out = {{"capacity", curve->capacity()},
                         {"volume", world::volume_at_level(*curve, level)},
                         {"radius", radius}};
             if (curve->spill == world::k_drains_off) {
                 out["spill"] = nullptr;
             } else {
                 out["spill"] = sample_point(*grid, static_cast<usize>(curve->spill));
                 out["spill"]["level"] = curve->spill_level();
             }
             return add_waters(state, context, {std::move(lake)}, std::move(out));
         }});

    add(registry, state,
        {"trace_river",
         "Makes the river `flow` cubic metres a second of water starting at (x, z) would become, following "
         "the ground downhill until it leaves the loaded ground within `radius` metres (default 512, at "
         "most 1024 samples: about two seconds): a river named `name` (width from its flow, w = 3 sqrt(Q) "
         "metres; depth and speed by Manning's rule), and with `lakes` (default true) a lake "
         "(\"<name> lake 1\", ...) in each basin it fills on the way that covers 100 square metres or "
         "more and is 0.25 m deep or more (as many as the scene has room for; `lakes_skipped` counts the "
         "rest). Making water moves no ground (only stomped water that runs fast cuts its bed, simulating): carve a bed with sculpt_terrain first if wanted. Returns "
         "the water made and the `radius` used. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "x", "z", "flow"}},
              {"properties",
               {{"name", name_schema()},
                {"x", {{"type", "number"}}},
                {"z", {{"type", "number"}}},
                {"flow", number(0.01, 100000, "Cubic metres a second (a brook 1, a river 50, a great river 5000).")},
                {"radius", number(16, 1024, "Metres of ground round (x, z) to follow it over (default 512).")},
                {"lakes", {{"type", "boolean"}, {"description", "Fill the basins it runs through (default true)."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             const double x = args["x"].get<double>(), z = args["z"].get<double>();
             const double flow = args["flow"].get<double>();
             const std::string name = args["name"].get<std::string>();
             double radius = args.value("radius", 512.0);
             usize seed = 0;
             const auto grid = ground_round(state.scene.terrain, x, z, radius, seed);
             if (!grid) return CommandResult::failure("no ground at (x, z)");
             const world::Drainage drainage = world::drain(*grid);
             const world::WaterSource source{seed, flow};
             const std::vector<double> q = world::route_flow(*grid, drainage, {&source, 1});
             // One source: nothing joins it, so its whole way down is one reach.
             const world::RiverNetwork river = world::river_network(*grid, drainage, q, flow * 0.999);
             if (river.size() != 1) return CommandResult::failure("the water leaves the ground at once from (x, z)");
             Water stream;
             stream.name = name;
             stream.kind = world::WaterKind::river;
             stream.path = world::river_path(*grid, drainage, river, 0, std::max(8.0, river.reaches()[0].width));
             if (stream.path.size() < 2) return CommandResult::failure("the water leaves the ground at once from (x, z)");
             const double depth = river.depth(0);
             const double speed = depth > 0.0 ? river.flow(0) / (river.reaches()[0].width * depth) : 0.0;
             stream.flow = static_cast<float>(std::clamp(speed, 0.0, 20.0));
             std::vector<Water> made{std::move(stream)};
             usize skipped = 0;
             if (args.value("lakes", true)) {
                 // Each basin it crosses: where the filled surface stands over the ground.
                 std::vector<u8> covered(grid->size(), 0);
                 const double cell = grid->spacing * grid->spacing;
                 for (const u32 s : river.reaches()[0].samples) {
                     const float level = drainage.filled[s];
                     if (covered[s] || level - grid->heights[s] < 0.05f) continue;
                     const world::Pool pool{s, level};
                     const std::vector<u32> extent = world::pool_extent(*grid, pool);
                     float deepest = 0.0f;
                     for (const u32 c : extent) {
                         covered[c] = 1;
                         deepest = std::max(deepest, level - grid->heights[c]);
                     }
                     if (static_cast<double>(extent.size()) * cell < k_least_lake_area || deepest < k_least_lake_depth) {
                         continue; // a puddle in the bed
                     }
                     if (state.scene.water.size() + made.size() >= world::k_max_waters) {
                         ++skipped;
                         continue;
                     }
                     Water lake;
                     lake.kind = world::WaterKind::lake;
                     lake.level = level;
                     lake.outline = world::basin_outline(*grid, pool, 0.5 * grid->spacing);
                     if (lake.outline.size() < 3) {
                         ++skipped;
                         continue;
                     }
                     lake.name = name + " lake " + std::to_string(made.size());
                     made.push_back(std::move(lake));
                 }
             }
             return add_waters(state, context, std::move(made), {{"radius", radius}, {"lakes_skipped", skipped}});
         }});

    add(registry, state,
        {"get_water",
         "Lists the bodies of water (every field, and the ground each covers as `bounds`), and with "
         "`points` ([x, z] metres, at most 4096) the water at each: the body's `name`, the surface's "
         "`level`, `depth` over the ground (null where there is no ground tile; water only where the "
         "ground is under the level), and a river's `flow` [x, z] m/s and `width`; null where there is none.",
         get_schema(),
         true,
         [&state](const Json& args, CommandContext&) {
             Json list = Json::array();
             for (const Water& w : state.scene.water) list.push_back(water_json(w));
             Json out = {{"water", std::move(list)}};
             if (args.contains("points")) {
                 Json at = Json::array();
                 for (const Json& p : args["points"]) {
                     const double x = p[0].get<double>(), z = p[1].get<double>();
                     const auto here = world::water_at(state.scene.water, x, z);
                     const std::optional<double> ground = state.scene.terrain.height_at(x, z);
                     if (!here || (ground && *ground >= here->level)) {
                         at.push_back(nullptr);
                         continue;
                     }
                     Json j = {{"name", here->water->name}, {"level", here->level}};
                     j["depth"] = ground ? Json(here->level - *ground) : Json(nullptr);
                     if (here->water->kind == world::WaterKind::river) {
                         j["flow"] = Json::array({here->flow_x, here->flow_z});
                         j["width"] = here->width;
                     }
                     at.push_back(std::move(j));
                 }
                 out["at"] = std::move(at);
             }
             return CommandResult::success(std::move(out));
         }});
    add(registry, state,
        {"set_live_water",
         "Live water in the editor: while not simulating, an edit to a lake or a river (its level, shore, "
         "path or flow; added) wakes the water round what changed, and it moves to its new shape (climbs a "
         "shore, floods what lies under a lake's new level, drains back, runs into a river's new bed) on "
         "the editor's own clock, then, still and left alone, bakes (settle_water). `on` false: an edit's new "
         "shape stands at once. `edit_pull` (0.1 to 100 a second, default 1): how fast water that was there "
         "before and after is drawn to its new level; `edit_speed` (1 to 16, default 8): how many times real time "
         "an edit's water runs (as far as 2 million cell steps a frame allow), so it settles and bakes sooner. "
         "Only what is given changes. View state: not saved.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}}},
                {"edit_pull", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 100}}},
                {"edit_speed", {{"type", "number"}, {"minimum", 1}, {"maximum", 16}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.water_wake == nullptr) return CommandResult::failure("live water is not available");
             WaterWake::Settings s = state.water_wake->settings();
             if (args.contains("on")) {
                 s.live_edits = args["on"].get<bool>();
                 if (s.live_edits) s.on = true; // (the moving water itself, which live edits need)
             }
             if (args.contains("edit_pull")) s.edit_pull = args["edit_pull"].get<float>();
             if (args.contains("edit_speed")) s.edit_speed = args["edit_speed"].get<float>();
             state.water_wake->set_settings(s);
             return CommandResult::success(live_water_json(*state.water_wake));
         }});
    add(registry, state,
        {"get_live_water",
         "Live water in the editor (set_live_water): `on`, `edit_pull`, whether water is `moving` after an "
         "edit (its `window`: x0, z0, x1, z1), how long it has lain `still_for` (seconds), whether it is "
         "`ready_to_bake`, and the windows `woken` by edits and `baked`, ever.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         true,
         [&state](const Json&, CommandContext&) {
             if (state.water_wake == nullptr) return CommandResult::failure("live water is not available");
             return CommandResult::success(live_water_json(*state.water_wake));
         }});
    add(registry, state,
        {"settle_water",
         "Bakes the water moving after an edit in the editor (set_live_water), once it lies still: the water "
         "standing where the scene has none (a hollow it ran into) becomes lakes at its level (new names, at "
         "most 8, none under 4 square metres), and it sleeps; the scene's own bodies stay as edited. The "
         "editor runs it by itself when the water has lain still and nothing was edited for half a second. "
         "Undoable. Fails with nothing moving, or while it still moves.",
         Json{{"type", "object"}, {"additionalProperties", false}},
         false,
         [&state](const Json&, CommandContext& context) {
             WaterWake* wake = state.water_wake;
             if (wake == nullptr || !wake->editing()) return CommandResult::failure("no water is moving after an edit");
             if (wake->scene() != state.scene.identity()) return CommandResult::failure("the moving water is another scene's");
             if (wake->edit_waiting()) return CommandResult::failure("an edit is still to be followed");
             if (!wake->settled()) return CommandResult::failure("the water is still moving");
             const double square = wake->grid() != nullptr ? 2.0 * static_cast<double>(wake->grid()->spacing()) : 1.0;
             std::vector<Water> lakes = WaterWake::standing(state.scene, wake->leave(state.scene), square);
             (void)wake->take_rising();
             Waters before = state.scene.water;
             Json names = Json::array();
             for (Water& lake : lakes) {
                 if (state.scene.water.size() >= world::k_max_waters || find(state.scene.water, lake.name) != nullptr) continue;
                 names.push_back(lake.name);
                 state.scene.water.push_back(std::move(lake));
             }
             if (!names.empty()) record(state, context, std::move(before), state.scene.water);
             wake->baked(state.scene);
             return CommandResult::success({{"lakes", std::move(names)}, {"live_water", live_water_json(*wake)}});
         }});
}

} // namespace giant::editor
