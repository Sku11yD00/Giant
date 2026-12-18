#include "road_bake.h"

#include "editor_commands.h"
#include "road_wear.h"
#include "world_streaming.h"

#include "giant/core/assert.h"

#include "giant/world/cell.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace giant::editor {

namespace {

// How far from a path's edge its along nodes place (their offset and a spacing along).
double along_reach(std::span<const world::ScatterLayer> layers) {
    double reach = 0.0;
    for (const world::ScatterLayer& l : layers) {
        if (!l.graph) continue;
        for (const world::ScatterNode& n : l.graph->nodes) {
            if (n.op == world::ScatterOp::along) {
                reach = std::max(reach, static_cast<double>(std::fabs(n.offset)) + static_cast<double>(n.spacing));
            }
        }
    }
    return reach;
}

// The gaps of [from, to) between the stretches already baked.
std::vector<std::pair<double, double>> gaps_of(const world::BakedStretches& baked, double from, double to) {
    std::vector<std::pair<double, double>> out;
    double at = from;
    for (const world::BakedStretch& b : baked) {
        if (b.to <= at) continue;
        if (b.from >= to) break;
        if (b.from > at) out.emplace_back(at, b.from);
        at = std::max(at, b.to);
        if (at >= to) break;
    }
    if (at < to) out.emplace_back(at, to);
    // (Slivers under a centimetre left out: nothing lies on them, a slot is a metre.)
    std::erase_if(out, [](const auto& g) { return g.second - g.first < 0.01; });
    return out;
}

} // namespace

std::optional<std::string> bake_stretch(const world::Scene& scene, usize step_index, double from, double to, bool streamed,
                                        world::RecipeStep& out, BakeCounts& counts) {
    const world::GroundRecipe& recipe = scene.recipe;
    if (step_index >= recipe.steps.size()) return "no such step";
    const world::RecipeStep& step = recipe.steps[step_index];
    if (step.kind != world::RecipeStepKind::path) return "only a path step can be baked";
    if (!step.enabled) return "the path step is turned off";
    const std::vector<world::RecipePathSample> line = world::recipe_path_spline(step.path);
    if (line.size() < 2) return "the path has no length";
    const double total = line.back().along;
    from = std::clamp(from, 0.0, total);
    to = std::clamp(to, 0.0, total);
    if (!(to > from)) return "the stretch is empty (it must lie along the path: 0 to " + std::to_string(total) + " m)";
    const std::vector<std::pair<double, double>> gaps = gaps_of(step.baked, from, to);
    if (gaps.empty()) return "that stretch is baked already";
    if (step.baked.size() + gaps.size() > world::k_max_baked_stretches) {
        return "a path has at most " + std::to_string(world::k_max_baked_stretches) + " baked stretches (unbake some)";
    }

    const std::vector<world::ScatterLayer> layers = world::placed_layers(scene.scatter, scene.scatter_graphs);
    const world::ScatterFeatures before =
        world::make_scatter_features(world::scatter_feature_inputs(scene.water, recipe, scene.places, layers));
    const double reach = along_reach(layers);
    usize decals = 0, items = 0;
    for (const world::BakedStretch& b : step.baked) {
        decals += b.decals.size();
        items += b.items.size();
    }
    std::vector<world::BakedStretch> added;
    for (const auto& [g0, g1] : gaps) {
        world::BakedStretch b;
        b.from = g0;
        b.to = g1;
        for (const world::BakedDecal& d : RoadWear::bake(step, g0, g1)) b.decals.push_back(d);
        if (reach > 0.0) {
            // The features with this gap baked: its along points gone, so the difference is theirs.
            world::GroundRecipe marked = recipe;
            world::RecipeStep& s = marked.steps[step_index];
            world::BakedStretch mark;
            mark.from = g0;
            mark.to = g1;
            std::vector<world::BakedStretch>& list = s.baked.edit();
            list.insert(std::upper_bound(list.begin(), list.end(), mark,
                                         [](const world::BakedStretch& a, const world::BakedStretch& c) { return a.from < c.from; }),
                        mark);
            const world::ScatterFeatures after =
                world::make_scatter_features(world::scatter_feature_inputs(scene.water, marked, scene.places, layers));
            // The cells its corridor covers: within its half width and the along nodes' reach.
            std::unordered_set<world::CellCoord, world::CellCoordHash> seen;
            std::vector<world::CellCoord> cells;
            for (usize k = 0; k + 1 < line.size(); ++k) {
                if (line[k + 1].along < g0 || line[k].along > g1) continue;
                const double r = 0.5 * static_cast<double>(std::max(line[k].width, line[k + 1].width)) + reach + 1.0;
                const world::CellCoord lo = world::cell_of(DVec3{std::min(line[k].x, line[k + 1].x) - r, 0.0, std::min(line[k].z, line[k + 1].z) - r});
                const world::CellCoord hi = world::cell_of(DVec3{std::max(line[k].x, line[k + 1].x) + r, 0.0, std::max(line[k].z, line[k + 1].z) + r});
                for (i32 z = lo.z; z <= hi.z; ++z) {
                    for (i32 x = lo.x; x <= hi.x; ++x) {
                        if (seen.insert({x, z}).second) cells.push_back({x, z});
                    }
                }
            }
            std::sort(cells.begin(), cells.end(), [](world::CellCoord a, world::CellCoord c) { return a.z != c.z ? a.z < c.z : a.x < c.x; });
            if (streamed) {
                for (const world::CellCoord c : cells) {
                    if (scene.terrain.find(c) == nullptr) {
                        return "the ground along that stretch is not all loaded (bring it in: go near it, then bake)";
                    }
                }
            }
            std::vector<world::ScatterFrozen> frozen;
            for (const world::CellCoord c : cells) world::scatter_frozen(layers, scene.terrain, c, before, after, frozen);
            for (const world::ScatterFrozen& f : frozen) {
                const std::string& name = layers[f.layer].name;
                auto at = std::find(b.layers.begin(), b.layers.end(), name);
                if (at == b.layers.end()) {
                    if (b.layers.size() >= world::k_max_baked_layers) {
                        return "a stretch's things come from at most " + std::to_string(world::k_max_baked_layers) + " layers";
                    }
                    at = b.layers.insert(b.layers.end(), name);
                }
                world::BakedItem it;
                it.layer = static_cast<u32>(at - b.layers.begin());
                it.item = f.item;
                it.x = f.x;
                it.z = f.z;
                it.scale = f.scale;
                it.yaw = f.yaw;
                it.align = f.align;
                it.sink = f.sink;
                b.items.push_back(it);
            }
        }
        decals += b.decals.size();
        items += b.items.size();
        if (decals > world::k_max_baked_decals || items > world::k_max_baked_items) {
            return "too much to bake: a path keeps at most " + std::to_string(world::k_max_baked_decals) + " baked decals and " +
                   std::to_string(world::k_max_baked_items) + " baked things (bake a shorter stretch)";
        }
        counts.stretches.emplace_back(g0, g1);
        counts.decals += b.decals.size();
        counts.items += b.items.size();
        added.push_back(std::move(b));
    }
    out = step;
    std::vector<world::BakedStretch>& list = out.baked.edit();
    for (world::BakedStretch& b : added) list.push_back(std::move(b));
    std::sort(list.begin(), list.end(), [](const world::BakedStretch& a, const world::BakedStretch& c) { return a.from < c.from; });
    if (const auto bad = world::check_recipe_step(out)) return *bad;
    return std::nullopt;
}

Crushed crush_baked(world::GroundRecipe& recipe, std::span<const ScatterPlacer::Crusher> dents,
                    std::span<const world::ScatterLayer> layers, float deep) {
    Crushed out;
    if (dents.empty()) return out;
    struct Near {
        PhysicsState::DentMark mark;
        double c = 1.0, s = 0.0, reach = 0.0;
    };
    std::vector<Near> near;
    near.reserve(dents.size());
    for (const ScatterPlacer::Crusher& d : dents) {
        Near n;
        n.mark.dent = d.dent;
        n.mark.x = d.x;
        n.mark.z = d.z;
        n.c = std::cos(static_cast<double>(d.dent.yaw));
        n.s = std::sin(static_cast<double>(d.dent.yaw));
        n.reach = world::dent_reach(d.dent);
        near.push_back(n);
    }
    // Whether a layer's item is soft (not a tree, which falls, nor a kit, which stands).
    const auto soft = [&](const std::string& layer, u32 item) {
        for (const world::ScatterLayer& l : layers) {
            if (l.name != layer) continue;
            return item >= l.items.size() || (!l.items[item].tree && l.items[item].shape != world::Shape::kit);
        }
        return true;
    };
    for (world::RecipeStep& step : recipe.steps) {
        if (step.baked.empty()) continue;
        for (world::BakedStretch& b : step.baked.edit()) {
            const usize had = b.items.size();
            std::erase_if(b.items, [&](const world::BakedItem& it) {
                if (it.layer >= b.layers.size() || !soft(b.layers[it.layer], it.item)) return false;
                double lowered = 0.0;
                for (const Near& d : near) {
                    const double dx = it.x - d.mark.x, dz = it.z - d.mark.z;
                    if (std::abs(dx) > d.reach || std::abs(dz) > d.reach) continue;
                    lowered -= static_cast<double>(world::dent_offset(d.mark.dent, dx * d.c + dz * d.s, dz * d.c - dx * d.s));
                }
                return lowered >= static_cast<double>(deep * it.scale);
            });
            out.items += had - b.items.size();
            const usize had_decals = b.decals.size();
            std::erase_if(b.decals, [&](const world::BakedDecal& bd) {
                const render::Decal d = RoadWear::decal_of(bd);
                for (const Near& n : near) {
                    if (RoadWear::in_bowl(n.mark, d)) return true;
                }
                return false;
            });
            out.decals += had_decals - b.decals.size();
        }
    }
    return out;
}

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

// The path step a command names: `step` (its index in the recipe) or `name` (the first of that name).
std::optional<usize> named_step(const EditorState& state, const Json& args, std::string& error) {
    const std::vector<world::RecipeStep>& steps = state.scene.recipe.steps;
    if (args.contains("step") == args.contains("name")) {
        error = "give the path step as `step` (its index) or `name`, one of them";
        return std::nullopt;
    }
    usize k = steps.size();
    if (args.contains("step")) {
        k = args["step"].get<usize>();
    } else {
        const std::string name = args["name"].get<std::string>();
        for (usize i = 0; i < steps.size(); ++i) {
            if (steps[i].name == name) {
                k = i;
                break;
            }
        }
    }
    if (k >= steps.size()) {
        error = "the recipe has no such step";
        return std::nullopt;
    }
    if (steps[k].kind != world::RecipeStepKind::path) {
        error = "that step is not a path";
        return std::nullopt;
    }
    return k;
}

Json stretches_json(const world::BakedStretches& baked) {
    Json out = Json::array();
    for (const world::BakedStretch& b : baked) {
        out.push_back({{"from", b.from}, {"to", b.to}, {"decals", b.decals.size()}, {"items", b.items.size()}});
    }
    return out;
}

// Puts `step` in the recipe at `k`, undoably (a look: the ground is not touched).
void set_step(EditorState& state, CommandContext& context, usize k, world::RecipeStep step) {
    auto was = std::make_shared<const world::RecipeStep>(state.scene.recipe.steps[k]);
    auto is = std::make_shared<const world::RecipeStep>(std::move(step));
    const auto put = [&state, k](const world::RecipeStep& s) {
        if (k < state.scene.recipe.steps.size()) state.scene.recipe.steps[k] = s;
    };
    context.record(scene_change(state, [put, was] { put(*was); }, [put, is] { put(*is); }));
    put(*is);
}

Json step_schema() {
    return {{"step", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_recipe_steps - 1},
                      {"description", "The path step's index in the ground recipe (get_ground_recipe)."}}},
            {"name", {{"type", "string"}, {"maxLength", world::k_max_recipe_name}, {"description", "Or the path step's name."}}}};
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "road command could not be registered");
}

} // namespace

void register_road_commands(ai::CommandRegistry& registry, EditorState& state) {
    Json bake_props = step_schema();
    bake_props["mode"] = {{"type", "string"},
                          {"enum", {"stretch", "next", "whole"}},
                          {"description", "stretch: [from, to] metres along it; next: `length` metres on from where its "
                                          "last baked stretch ends (its start if none); whole: all of it. Default stretch."}};
    bake_props["from"] = {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_recipe_path_length},
                          {"description", "stretch: metres along the path (from its first point) it starts at."}};
    bake_props["to"] = {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_recipe_path_length},
                        {"description", "stretch: metres along the path it ends at."}};
    bake_props["length"] = {{"type", "number"}, {"minimum", 1}, {"maximum", world::k_max_recipe_path_length},
                            {"description", "next: metres to bake (default 64)."}};
    add(registry,
        {"bake_path",
         "Bakes a stretch of a path step (a trail or road; a plain path's scatter too): what the rules put "
         "on it now, its wear decals (cracks, patches, potholes, ruts, mud) and what scatter layers with an "
         "along-paths node place there (rocks, roots, sticks), frozen into the step and saved with the scene. "
         "A baked stretch stays as it is whatever later changes the rules (wear, the layers, the path moved: "
         "its things stay where they were); the rest of the path stays procedural, and unbake_path hands a "
         "stretch back. Baked things stand on the ground as it is (a sculpt or a kept crater never leaves "
         "them floating); keep_damage takes away those a stomp crushed. Parts already baked are skipped "
         "(the gaps between become stretches). In an open world the ground along it must be loaded. Returns "
         "the stretches added (`added`: from, to), how many `decals` and `items` they hold, and every "
         "stretch of the path now (`baked`). Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", bake_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             const world::RecipeStep& step = state.scene.recipe.steps[*k];
             const std::vector<world::RecipePathSample> line = world::recipe_path_spline(step.path);
             const double total = line.empty() ? 0.0 : line.back().along;
             const std::string mode = args.value("mode", std::string("stretch"));
             double from = 0.0, to = total;
             if (mode == "stretch") {
                 if (!args.contains("from") || !args.contains("to")) return CommandResult::failure("stretch takes `from` and `to`");
                 from = args["from"].get<double>();
                 to = args["to"].get<double>();
             } else if (mode == "next") {
                 from = step.baked.empty() ? 0.0 : step.baked.back().to;
                 to = std::min(total, from + args.value("length", 64.0));
                 if (!(to > from)) return CommandResult::failure("the path is baked to its end");
             }
             const bool streamed = state.world != nullptr && state.world->active(state.scene_generation);
             world::RecipeStep out;
             BakeCounts counts;
             if (const auto bad = bake_stretch(state.scene, *k, from, to, streamed, out, counts)) {
                 return CommandResult::failure(*bad);
             }
             set_step(state, context, *k, std::move(out));
             Json added = Json::array();
             for (const auto& [a, b] : counts.stretches) added.push_back({{"from", a}, {"to", b}});
             return CommandResult::success({{"added", std::move(added)},
                                            {"decals", counts.decals},
                                            {"items", counts.items},
                                            {"length", total},
                                            {"baked", stretches_json(state.scene.recipe.steps[*k].baked)}});
         }});

    Json unbake_props = step_schema();
    unbake_props["from"] = {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_recipe_path_length},
                            {"description", "Only the stretches reaching past this many metres along it (default: all)."}};
    unbake_props["to"] = {{"type", "number"}, {"minimum", 0}, {"maximum", world::k_max_recipe_path_length},
                          {"description", "Only the stretches starting before this many metres along it (default: all)."}};
    add(registry,
        {"unbake_path",
         "Hands a path step's baked stretches back to the rules (bake_path): all of them, or those touching "
         "[from, to] metres along it, whole. What lies there is procedural again, as the rules have it now "
         "(things a stomp crushed while baked come back). Returns how many stretches went (`removed`) and "
         "those left (`baked`). Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", unbake_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             const double from = args.value("from", 0.0);
             const double to = args.value("to", world::k_max_recipe_path_length);
             world::RecipeStep out = state.scene.recipe.steps[*k];
             const usize had = out.baked.size();
             if (had > 0) std::erase_if(out.baked.edit(), [&](const world::BakedStretch& b) { return b.to > from && b.from < to; });
             const usize removed = had - out.baked.size();
             if (removed == 0) return CommandResult::failure("no baked stretch there");
             set_step(state, context, *k, std::move(out));
             return CommandResult::success({{"removed", removed}, {"baked", stretches_json(state.scene.recipe.steps[*k].baked)}});
         }});
}

} // namespace giant::editor
