#include "road_bake.h"

#include "editor_commands.h"
#include "road_dress.h"
#include "road_edit.h"
#include "road_wear.h"
#include "world_streaming.h"

#include "giant/core/assert.h"

#include "giant/world/road_props.h"
#include "giant/world/cell.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace giant::editor {

namespace {

// How far from a path's edge its along nodes place (their offset and a spacing along), and which
// layers have one aimed at paths (only those can place differently once a stretch is baked).
double along_reach(std::span<const world::ScatterLayer> layers, std::vector<bool>& along) {
    double reach = 0.0;
    along.assign(layers.size(), false);
    for (usize k = 0; k < layers.size(); ++k) {
        if (!layers[k].graph) continue;
        for (const world::ScatterNode& n : layers[k].graph->nodes) {
            if (n.op == world::ScatterOp::along && n.to == world::ScatterFeature::paths) {
                reach = std::max(reach, static_cast<double>(std::fabs(n.offset)) + static_cast<double>(n.spacing));
                along[k] = true;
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
                                        world::RecipeStep& out, BakeCounts& counts, const Vec3& tint) {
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
    std::vector<bool> along;
    const double reach = along_reach(layers, along);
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
        for (const world::BakedDecal& d : RoadWear::bake(step, g0, g1, tint)) b.decals.push_back(d);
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
            for (const world::CellCoord c : cells) {
                world::scatter_frozen(layers, scene.terrain, c, before, after, frozen, &along);
                // (Past the limits: refused now, not after the whole stretch is placed.)
                if (items + frozen.size() > world::k_max_baked_items) break;
            }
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

Crushed crush_baked(world::GroundRecipe& recipe, std::span<const ScatterPlacer::Crusher> crushers,
                    std::span<const PhysicsState::DentMark> dents, std::span<const world::ScatterLayer> layers, float deep) {
    Crushed out;
    if (crushers.empty() && dents.empty()) return out;
    // The crushers by the 32 m squares their reach covers (a run keeps thousands; a thing looks at
    // its square's few), as the scatter's cells do.
    constexpr double k_square = 32.0;
    const auto square_of = [](double v) { return static_cast<i64>(std::floor(v / k_square)); };
    const auto key_of = [](i64 x, i64 z) { return (static_cast<u64>(static_cast<u32>(x)) << 32) | static_cast<u32>(z); };
    struct Near {
        const ScatterPlacer::Crusher* d = nullptr;
        double c = 1.0, s = 0.0, reach = 0.0;
    };
    std::vector<Near> near;
    std::vector<u32> huge;
    std::unordered_map<u64, std::vector<u32>> squares;
    for (const ScatterPlacer::Crusher& d : crushers) {
        const double reach = world::dent_reach(d.dent);
        if (!(reach > 0.0)) continue;
        const auto k = static_cast<u32>(near.size());
        near.push_back({&d, std::cos(static_cast<double>(d.dent.yaw)), std::sin(static_cast<double>(d.dent.yaw)), reach});
        if (reach > 4096.0) { // (a huge one: looked at by every thing rather than binned)
            huge.push_back(k);
            continue;
        }
        for (i64 j = square_of(d.z - reach); j <= square_of(d.z + reach); ++j) {
            for (i64 i = square_of(d.x - reach); i <= square_of(d.x + reach); ++i) squares[key_of(i, j)].push_back(k);
        }
    }
    // The wear's dents (every one RoadWear cleared by) the same way, by their bowls' reach.
    std::unordered_map<u64, std::vector<u32>> bowls;
    std::vector<u32> huge_bowls;
    for (u32 k = 0; k < dents.size(); ++k) {
        const PhysicsState::DentMark& d = dents[k];
        const double reach = d.dent.radius * static_cast<double>(std::max(1.0f, d.dent.stretch));
        if (!(reach > 0.0)) continue;
        if (reach > 4096.0) {
            huge_bowls.push_back(k);
            continue;
        }
        for (i64 j = square_of(d.z - reach); j <= square_of(d.z + reach); ++j) {
            for (i64 i = square_of(d.x - reach); i <= square_of(d.x + reach); ++i) bowls[key_of(i, j)].push_back(k);
        }
    }
    const auto lowered_at = [&](double x, double z) {
        double lowered = 0.0;
        const auto by = [&](u32 k) {
            const Near& n = near[k];
            const double dx = x - n.d->x, dz = z - n.d->z;
            if (std::abs(dx) > n.reach || std::abs(dz) > n.reach) return;
            lowered -= static_cast<double>(world::dent_offset(n.d->dent, dx * n.c + dz * n.s, dz * n.c - dx * n.s));
        };
        for (const u32 k : huge) by(k);
        const auto it = squares.find(key_of(square_of(x), square_of(z)));
        if (it != squares.end()) {
            for (const u32 k : it->second) by(k);
        }
        return lowered;
    };
    const auto in_a_bowl = [&](const world::BakedDecal& bd) {
        const auto it = bowls.find(key_of(square_of(bd.x), square_of(bd.z)));
        if (it == bowls.end() && huge_bowls.empty()) return false;
        const render::Decal d = RoadWear::decal_of(bd);
        for (const u32 k : huge_bowls) {
            if (RoadWear::in_bowl(dents[k], d)) return true;
        }
        if (it != bowls.end()) {
            for (const u32 k : it->second) {
                if (RoadWear::in_bowl(dents[k], d)) return true;
            }
        }
        return false;
    };
    for (world::RecipeStep& step : recipe.steps) {
        if (step.baked.empty()) continue;
        // Which of each stretch's layers' items are soft (not a tree, which falls, nor a kit,
        // which stands), and what goes: looked at first, the list changed only when something does.
        std::vector<std::vector<bool>> gone_items(step.baked.size()), gone_decals(step.baked.size());
        bool any = false;
        for (usize s = 0; s < step.baked.size(); ++s) {
            const world::BakedStretch& b = step.baked[s];
            std::vector<const world::ScatterLayer*> of(b.layers.size(), nullptr);
            for (usize l = 0; l < b.layers.size(); ++l) {
                for (const world::ScatterLayer& layer : layers) {
                    if (layer.name == b.layers[l]) of[l] = &layer;
                }
            }
            gone_items[s].assign(b.items.size(), false);
            for (usize i = 0; i < b.items.size() && !near.empty(); ++i) {
                const world::BakedItem& it = b.items[i];
                if (it.layer >= of.size()) continue;
                const world::ScatterLayer* l = of[it.layer];
                const bool soft = l == nullptr || it.item >= l->items.size() ||
                                  (!l->items[it.item].tree && l->items[it.item].shape != world::Shape::kit);
                if (soft && lowered_at(it.x, it.z) >= static_cast<double>(deep * it.scale)) {
                    gone_items[s][i] = true;
                    any = true;
                }
            }
            gone_decals[s].assign(b.decals.size(), false);
            for (usize i = 0; i < b.decals.size() && !dents.empty(); ++i) {
                if (in_a_bowl(b.decals[i])) {
                    gone_decals[s][i] = true;
                    any = true;
                }
            }
        }
        if (!any) continue; // (left shared: nothing copied)
        std::vector<world::BakedStretch>& list = step.baked.edit();
        // (Kept ones moved down in order, by the marks: no reliance on how erase_if visits.)
        const auto keep = [](auto& v, const std::vector<bool>& gone) {
            usize kept = 0;
            for (usize i = 0; i < v.size(); ++i) {
                if (!gone[i]) v[kept++] = v[i];
            }
            const usize went = v.size() - kept;
            v.resize(kept);
            return went;
        };
        for (usize s = 0; s < list.size(); ++s) {
            out.items += keep(list[s].items, gone_items[s]);
            out.decals += keep(list[s].decals, gone_decals[s]);
        }
    }
    return out;
}

std::optional<usize> named_path_step(const EditorState& state, const ai::Json& args, std::string& error) {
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
        const std::vector<std::string> names = path_names(state.scene.recipe);
        if (!name.empty()) k = static_cast<usize>(std::find(names.begin(), names.end(), name) - names.begin());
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

void put_path_step(EditorState& state, ai::CommandContext& context, usize k, world::RecipeStep step) {
    // (A drag's next value takes the last one's place in the undo step: one copy of a road's hand changes a drag.)
    if (const auto last = state.path_step_put.step.lock(); last && context.merging() && state.path_step_put.index == k &&
                                                           state.path_step_put.scene == state.scene_generation) {
        *last = std::move(step);
        state.scene.recipe.steps[k] = *last;
        return;
    }
    auto was = std::make_shared<const world::RecipeStep>(state.scene.recipe.steps[k]);
    auto is = std::make_shared<world::RecipeStep>(std::move(step));
    state.path_step_put = {is, k, state.scene_generation};
    const auto put = [&state, k](const world::RecipeStep& s) {
        if (k < state.scene.recipe.steps.size()) state.scene.recipe.steps[k] = s;
    };
    context.record(scene_change(state, [put, was] { put(*was); }, [put, is] { put(*is); }));
    put(*is);
}

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

Json stretches_json(const world::BakedStretches& baked) {
    Json out = Json::array();
    for (const world::BakedStretch& b : baked) {
        out.push_back({{"from", b.from}, {"to", b.to}, {"decals", b.decals.size()}, {"items", b.items.size()}});
    }
    return out;
}

Json step_schema() {
    return {{"step", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_recipe_steps - 1},
                      {"description", "The path step's index in the ground recipe (get_ground_recipe)."}}},
            {"name", {{"type", "string"}, {"maxLength", world::k_max_recipe_name}, {"description", "Or the path's name (one with none, or another's, is \"Road 2\" and so on)."}}}};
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
             const std::optional<usize> k = named_path_step(state, args, error);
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
             // (A textured road's wear takes its shades from its image: baked before that is
             // read, they would be kept wrong.)
             if (state.road_wear != nullptr && !state.road_wear->tint_known(state.scene.recipe, *k)) {
                 return CommandResult::failure("the road's colour image is not read yet: bake again in a moment");
             }
             world::RecipeStep out;
             BakeCounts counts;
             if (const auto bad = bake_stretch(state.scene, *k, from, to, streamed, out, counts,
                                               state.road_wear != nullptr ? state.road_wear->tint_of(state.scene.recipe, *k)
                                                                          : Vec3{1.0f, 1.0f, 1.0f})) {
                 return CommandResult::failure(*bad);
             }
             put_path_step(state, context, *k, std::move(out));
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
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             const double from = args.value("from", 0.0);
             const double to = args.value("to", world::k_max_recipe_path_length);
             world::RecipeStep out = state.scene.recipe.steps[*k];
             const usize had = out.baked.size();
             // Those overlapping [from, to) (a neighbour only touching it stays); a point asked for
             // (from = to) takes the stretch it lies in.
             const auto hit = [&](const world::BakedStretch& b) {
                 return from < to ? b.to > from && b.from < to : b.from <= from && from < b.to;
             };
             if (had > 0) std::erase_if(out.baked.edit(), hit);
             const usize removed = had - out.baked.size();
             if (removed == 0) return CommandResult::failure("no baked stretch there");
             put_path_step(state, context, *k, std::move(out));
             return CommandResult::success({{"removed", removed}, {"baked", stretches_json(state.scene.recipe.steps[*k].baked)}});
         }});

    Json dress_props = step_schema();
    dress_props["style"] = {{"type", "string"}, {"enum", {"none", "country", "town", "highway", "trail"}},
                            {"description", "country (default for a road): power poles with wires, guard rails on tight bends "
                                            "and drops, bend chevrons, speed signs; town: street lamps, speed signs; highway: "
                                            "guard rails, marker posts, speed signs, power poles further out; trail (default "
                                            "for a trail): waymark posts; none: takes every prop off."}};
    dress_props["speed"] = {{"type", "number"}, {"minimum", 10}, {"maximum", 300},
                            {"description", "The speed it is driven at (km/h; default the style's: country 60, highway 110): "
                                            "bends too tight for it are guarded."}};
    add(registry,
        {"dress_road",
         "Dresses a trail or road with ready-made roadside props that place themselves: puts a style's rules on the "
         "path step (its `props`, replacing those there and any prop changed by hand) and makes the kits they stand "
         "(named \"roadside ...\") that the scene does not have; a kit of that name already in the scene is used as it "
         "is, so replacing one with your own model changes every road. Props follow the path when it moves and keep "
         "off other roads. Change the rules with set_ground_recipe, one prop with change_road_prop. Returns the rules' "
         "kits, those made (`kits_made`) and how many props stand (`count`). Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", dress_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             world::RecipeStep step = state.scene.recipe.steps[*k];
             if (step.surface == world::PathSurface::plain) return CommandResult::failure("only a trail or road is dressed (its `surface`)");
             const std::string usual = step.surface == world::PathSurface::trail ? "trail" : "country";
             const std::optional<Roadside> style = roadside_from_string(args.value("style", usual));
             if (!style) return CommandResult::failure("style must be none, country, town, highway or trail");
             step.props = roadside_rules(*style, args.value("speed", 0.0f));
             step.prop_changes.clear();
             if (const std::optional<std::string> bad = world::check_recipe_step(step)) return CommandResult::failure(*bad);
             auto kits_before = std::make_shared<const std::vector<world::Kit>>(state.scene.kits);
             std::vector<world::Kit> kits = state.scene.kits;
             Json made = Json::array(), used = Json::array();
             for (const world::RoadPropRule& r : step.props) {
                 used.push_back(r.kit);
                 if (std::any_of(kits.begin(), kits.end(), [&](const world::Kit& have) { return have.name == r.kit; })) continue;
                 if (std::optional<world::Kit> kit = roadside_kit(r.kit)) {
                     kits.push_back(std::move(*kit));
                     made.push_back(r.kit);
                 }
             }
             auto kits_after = std::make_shared<const std::vector<world::Kit>>(std::move(kits));
             auto was = std::make_shared<const world::RecipeStep>(state.scene.recipe.steps[*k]);
             auto is = std::make_shared<const world::RecipeStep>(std::move(step));
             const bool new_kits = !made.empty();
             const auto put = [&state, k = *k, new_kits](const world::RecipeStep& s, const std::vector<world::Kit>& all) {
                 if (new_kits) state.scene.kits = all;
                 if (k < state.scene.recipe.steps.size()) state.scene.recipe.steps[k] = s;
             };
             context.record(scene_change(state, [put, was, kits_before] { put(*was, *kits_before); },
                                         [put, is, kits_after] { put(*is, *kits_after); }));
             put(*is, *kits_after);
             const std::vector<world::SurfacedPath> paths = world::surfaced_paths(state.scene.recipe);
             const world::RoadPropRoads roads(paths);
             const usize count = world::road_prop_places(world::recipe_path_spline(is->path), is->props, {},
                                                         [&](double x, double z) { return state.scene.terrain.height_at(x, z); },
                                                         [&](double x, double z, double along) { return roads.taken(is->path, x, z, along); })
                                     .size();
             return CommandResult::success({{"kits", std::move(used)}, {"kits_made", std::move(made)}, {"count", count}});
         }});

    Json list_props = step_schema();
    list_props["rule"] = {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_road_prop_rules - 1},
                          {"description", "Only this rule's props (its index in the step's `props`)."}};
    list_props["near"] = {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
                          {"description", "[x, z]: the props nearest this spot first (to find the one to change)."}};
    list_props["limit"] = {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000},
                           {"description", "How many to list (default 100)."}};
    add(registry,
        {"get_road_props",
         "Lists the roadside props a path step's `props` rules stand along it (set_ground_recipe: power poles "
         "with wires, signs, guard rails on bends and drops): how many each rule places (`rules`: kit, placing, "
         "count), the `wires` between them, kits named that the scene does not have (`missing_kits`: they draw "
         "nothing), those taken away by hand (`removed`: rule, slot), and the props themselves (`props`: name (what place_road_prop and remove_road_prop take), rule, slot, yaw (degrees), x, z, along, side, kit, changed), along the "
         "path or nearest `near` first. A prop's rule and slot name it for change_road_prop; they stay the same "
         "while the path's line and the rule's spacing do.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", list_props}},
         true,
         [&state](const Json& args, CommandContext&) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             const world::RecipeStep& step = state.scene.recipe.steps[*k];
             const std::vector<world::RecipePathSample> line = world::recipe_path_spline(step.path);
             const world::RoadPropGround ground = [&](double x, double z) { return state.scene.terrain.height_at(x, z); };
             const std::vector<world::SurfacedPath> paths = world::surfaced_paths(state.scene.recipe);
             const world::RoadPropRoads roads(paths);
             std::vector<world::RoadPropPlace> places =
                 world::road_prop_places(line, step.props, step.prop_changes, ground,
                                         [&](double x, double z, double along) { return roads.taken(step.path, x, z, along); });
             usize wires = 0;
             for (const world::RoadPropWire& w : world::road_prop_wires(places, step.props)) wires += step.props[w.rule].wire_count;
             Json rules = Json::array();
             Json missing = Json::array();
             for (usize r = 0; r < step.props.size(); ++r) {
                 const usize count = static_cast<usize>(
                     std::count_if(places.begin(), places.end(), [&](const world::RoadPropPlace& p) { return p.rule == r; }));
                 rules.push_back({{"kit", step.props[r].kit}, {"placing", world::to_string(step.props[r].placing)}, {"count", count}});
             }
             std::vector<std::string_view> seen;
             for (const world::RoadPropPlace& p : places) {
                 if (std::find(seen.begin(), seen.end(), p.kit) != seen.end()) continue;
                 seen.push_back(p.kit);
                 if (state.scene.find_kit(p.kit) == nullptr) missing.push_back(std::string(p.kit));
             }
             const usize total = places.size();
             if (args.contains("rule")) {
                 const u32 only = args["rule"].get<u32>();
                 std::erase_if(places, [&](const world::RoadPropPlace& p) { return p.rule != only; });
             }
             if (args.contains("near")) {
                 const double nx = args["near"][0].get<double>(), nz = args["near"][1].get<double>();
                 std::stable_sort(places.begin(), places.end(), [&](const world::RoadPropPlace& a, const world::RoadPropPlace& b) {
                     return (a.x - nx) * (a.x - nx) + (a.z - nz) * (a.z - nz) < (b.x - nx) * (b.x - nx) + (b.z - nz) * (b.z - nz);
                 });
             }
             Json removed = Json::array(); // (taken away by hand: not among the props, but reset by these)
             for (const world::RoadPropChange& c : step.prop_changes) {
                 if (c.removed) removed.push_back({{"rule", c.rule}, {"slot", c.slot}});
             }
             const usize limit = args.value("limit", usize{100});
             const std::string road = path_names(state.scene.recipe)[*k];
             Json props = Json::array();
             for (usize i = 0; i < places.size() && i < limit; ++i) {
                 const world::RoadPropPlace& p = places[i];
                 props.push_back({{"name", road_prop_name(road, p.rule, p.slot)}, {"rule", p.rule}, {"slot", p.slot},
                                  {"yaw", -static_cast<double>(p.yaw) * 57.29577951308232}, {"x", p.x}, {"z", p.z}, {"along", p.along},
                                  {"side", p.left ? "left" : "right"}, {"kit", std::string(p.kit)}, {"changed", p.changed}});
             }
             return CommandResult::success({{"count", total}, {"wires", wires}, {"rules", std::move(rules)},
                                            {"missing_kits", std::move(missing)}, {"changed", step.prop_changes.size()},
                                            {"removed", std::move(removed)},
                                            {"props", std::move(props)}});
         }});

    Json change_props = step_schema();
    change_props["rule"] = {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_road_prop_rules - 1},
                            {"description", "The prop's rule (get_road_props)."}};
    change_props["slot"] = {{"type", "integer"}, {"minimum", 0}, {"maximum", 2147483647}, {"description", "The prop's slot (get_road_props)."}};
    change_props["removed"] = {{"type", "boolean"}, {"description", "True: none stands there (a gap in the fence, a pole taken out)."}};
    change_props["dx"] = {{"type", "number"}, {"minimum", -64}, {"maximum", 64}, {"description", "Moved this many metres along x."}};
    change_props["dz"] = {{"type", "number"}, {"minimum", -64}, {"maximum", 64}, {"description", "Moved this many metres along z."}};
    change_props["turn"] = {{"type", "number"}, {"minimum", -7}, {"maximum", 7}, {"description", "Turned this many radians more."}};
    change_props["kit"] = {{"type", "string"}, {"maxLength", 128}, {"description", "Stands this kit instead of its rule's."}};
    change_props["reset"] = {{"type", "boolean"}, {"description", "True: the prop is its rule's again (the change dropped)."}};
    add(registry,
        {"change_road_prop",
         "Changes one roadside prop by hand, the rest staying automatic: takes it away (`removed`), moves it "
         "(`dx`, `dz`), turns it (`turn`), or stands another kit there (`kit`); what is not given is as its rule "
         "has it, and `reset` drops the change. The change is kept in the path step (`prop_changes`) and holds "
         "through everything made again around it, while the path's line and the rule's spacing stay. Returns "
         "how many props of the step are changed. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"rule", "slot"}}, {"properties", change_props}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             world::RecipeStep out = state.scene.recipe.steps[*k];
             const u32 rule = args["rule"].get<u32>(), slot = args["slot"].get<u32>();
             if (rule >= out.props.size()) return CommandResult::failure("the path has no such prop rule");
             const auto named = [&](const world::RoadPropChange& c) { return c.rule == rule && c.slot == slot; };
             if (args.value("reset", false)) {
                 // (Whether its place is there now or not: a change may outlive it.)
                 if (std::erase_if(out.prop_changes, named) == 0) return CommandResult::failure("that prop is not changed");
                 const usize left = out.prop_changes.size();
                 put_path_step(state, context, *k, std::move(out));
                 return CommandResult::success({{"changed", left}});
             }
             // (The place must be one its rule makes, whatever was changed before.)
             const std::vector<world::RecipePathSample> line = world::recipe_path_spline(out.path);
             const world::RoadPropGround ground = [&](double x, double z) { return state.scene.terrain.height_at(x, z); };
             const std::vector<world::RoadPropPlace> places = world::road_prop_places(line, out.props, {}, ground);
             if (std::none_of(places.begin(), places.end(),
                              [&](const world::RoadPropPlace& p) { return p.rule == rule && p.slot == slot; })) {
                 return CommandResult::failure("no prop of that rule stands in that slot (get_road_props lists them)");
             }
             std::erase_if(out.prop_changes, named);
             {
                 world::RoadPropChange change;
                 change.rule = rule;
                 change.slot = slot;
                 change.removed = args.value("removed", false);
                 change.dx = args.value("dx", 0.0f);
                 change.dz = args.value("dz", 0.0f);
                 change.turn = args.value("turn", 0.0f);
                 change.kit = args.value("kit", std::string());
                 if (!change.kit.empty() && state.scene.find_kit(change.kit) == nullptr) {
                     return CommandResult::failure("the scene has no kit \"" + change.kit + "\"");
                 }
                 if (!change.removed && change.dx == 0.0f && change.dz == 0.0f && change.turn == 0.0f && change.kit.empty()) {
                     return CommandResult::failure("give what to change: removed, dx, dz, turn or kit (or reset)");
                 }
                 out.prop_changes.push_back(std::move(change));
             }
             if (const std::optional<std::string> bad = world::check_recipe_step(out)) return CommandResult::failure(*bad);
             const usize changed = out.prop_changes.size();
             put_path_step(state, context, *k, std::move(out));
             return CommandResult::success({{"changed", changed}});
         }});
}

} // namespace giant::editor
