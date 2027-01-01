#include "road_edit.h"

#include "road_bake.h"
#include "road_props.h"

#include "giant/core/assert.h"
#include "giant/world/road_props.h"
#include "giant/world/roads.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;

double squared(double v) { return v * v; }

const char* new_path_base(world::PathSurface surface) {
    return surface == world::PathSurface::road ? "Road" : surface == world::PathSurface::trail ? "Trail" : "Path";
}

// Where step `k`'s rule stands the prop of `slot` changed by hand as `hand` says, clear of the roads beside it as
// RoadProps has it.
std::optional<world::RoadPropPlace> rule_place(const world::Scene& scene, usize k, u32 rule, u32 slot, std::span<const world::RoadPropChange> hand) {
    const world::RecipeStep& step = scene.recipe.steps[k];
    if (rule >= step.props.size()) return std::nullopt;
    const world::RoadPropRule& r = step.props[rule];
    world::RoadPropSpan span;
    span.only_rule = rule;
    const double along = static_cast<double>(r.start) + static_cast<double>(slot / 2) * static_cast<double>(r.spacing);
    span.from = along - 0.5 * static_cast<double>(r.spacing);
    span.to = along + 0.5 * static_cast<double>(r.spacing);
    const std::vector<world::RecipePathSample> line = world::recipe_path_spline(step.path);
    const auto find = [&](const world::RoadPropTaken& taken) -> std::optional<world::RoadPropPlace> {
        for (world::RoadPropPlace& p : world::road_prop_places(line, step.props, hand,
                                                               [&](double x, double z) { return scene.terrain.height_at(x, z); }, taken, span)) {
            if (p.slot != slot) continue;
            p.kit = {}; // (a view into rules that may go)
            return p;
        }
        return std::nullopt;
    };
    const std::optional<world::RoadPropPlace> alone = find({});
    if (!alone) return std::nullopt;
    // The roads near enough to be in its way (it moves along by 30 m at most).
    world::GroundRecipe near;
    for (const world::RecipeStep& s : scene.recipe.steps) {
        if (s.kind != world::RecipeStepKind::path || s.path.empty()) continue;
        double x0 = s.path[0].x, x1 = x0, z0 = s.path[0].z, z1 = z0;
        for (const world::RecipePathPoint& p : s.path) {
            x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), z0 = std::min(z0, p.z), z1 = std::max(z1, p.z);
        }
        // (Its line may bend out past its points, by less than the box's own size.)
        const double out = std::max(x1 - x0, z1 - z0) + static_cast<double>(world::k_max_recipe_path_width) + 32.0;
        if (alone->x < x0 - out || alone->x > x1 + out || alone->z < z0 - out || alone->z > z1 + out) continue;
        const world::RecipeArea area = world::recipe_step_area(s);
        if (!area.touches(alone->x - 40.0, alone->z - 40.0, alone->x + 40.0, alone->z + 40.0)) continue;
        world::RecipeStep& kept = near.steps.emplace_back();
        kept.kind = s.kind;
        kept.surface = s.surface;
        kept.path = s.path;
        kept.edge = s.edge;
    }
    const std::vector<world::SurfacedPath> paths = world::surfaced_paths(near);
    const world::RoadPropRoads roads(paths);
    return find([&](double x, double z, double at) { return roads.taken(step.path, x, z, at); });
}

// Whether a path through `points` may pass (x, z): each piece of its spline lies within the box of the four points
// it is made from, let out by that box's own size (more than it ever bends past them).
bool may_pass(const std::vector<world::RecipePathPoint>& points, double x, double z, double margin) {
    for (usize i = 0; i + 1 < points.size(); ++i) {
        double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300, half = 0.0;
        for (usize j = i > 0 ? i - 1 : 0; j < points.size() && j <= i + 2; ++j) {
            const world::RecipePathPoint& p = points[j];
            x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), z0 = std::min(z0, p.z), z1 = std::max(z1, p.z);
            half = std::max(half, 0.5 * static_cast<double>(p.width));
        }
        const double out = std::max(x1 - x0, z1 - z0) + half + margin;
        if (x >= x0 - out && x <= x1 + out && z >= z0 - out && z <= z1 + out) return true;
    }
    return false;
}

// `base` with " n" after it, cut to fit a name.
std::string numbered(std::string base, u32 n) {
    const std::string tail = " " + std::to_string(n);
    if (base.size() + tail.size() > world::k_max_recipe_name) {
        usize end = world::k_max_recipe_name - tail.size();
        while (end > 0 && (static_cast<unsigned char>(base[end]) & 0xC0u) == 0x80u) --end; // (not inside a letter)
        base.resize(end);
    }
    return base + tail;
}

} // namespace

Json kept_steps_json(const world::GroundRecipe& recipe) {
    Json list = Json::array();
    for (usize k = 0; k < recipe.steps.size(); ++k) list.push_back({{"same_as", k}});
    return list;
}

std::vector<std::string> path_names(const world::GroundRecipe& recipe) {
    std::vector<std::string> out(recipe.steps.size());
    std::unordered_set<std::string> taken;
    // The names given come first: a path without one never takes another's.
    for (usize k = 0; k < recipe.steps.size(); ++k) {
        const world::RecipeStep& s = recipe.steps[k];
        if (s.kind == world::RecipeStepKind::path && !s.name.empty() && taken.insert(s.name).second) out[k] = s.name;
    }
    for (usize k = 0; k < recipe.steps.size(); ++k) {
        const world::RecipeStep& s = recipe.steps[k];
        if (s.kind != world::RecipeStepKind::path || !out[k].empty()) continue;
        const std::string base = !s.name.empty() ? s.name : new_path_base(s.surface);
        for (u32 n = s.name.empty() ? 1 : 2; out[k].empty(); ++n) {
            std::string name = numbered(base, n);
            if (taken.insert(name).second) out[k] = std::move(name);
        }
    }
    return out;
}

std::string new_path_name(const world::GroundRecipe& recipe, world::PathSurface surface) {
    const std::vector<std::string> names = path_names(recipe);
    for (u32 n = 1;; ++n) {
        std::string name = std::string(new_path_base(surface)) + " " + std::to_string(n);
        if (std::find(names.begin(), names.end(), name) == names.end()) return name;
    }
}

std::vector<world::RoadPropChange> carry_prop_changes(const world::RecipeStep& was, const world::RecipeStep& now,
                                                      const world::Terrain& terrain) {
    std::vector<world::RoadPropChange> out;
    if (was.prop_changes.empty() || now.props.empty()) return out;
    const bool same_line = was.path == now.path;
    if (same_line && was.props == now.props) return was.prop_changes;
    // The rule each old one is now: the same one wherever it is in the list, else, in order, one of its kit and
    // placing (its numbers changed).
    constexpr usize k_none = ~usize{0};
    std::vector<usize> is(was.props.size(), k_none);
    std::vector<u8> used(now.props.size(), 0);
    const auto match = [&](const auto& alike) {
        for (usize r = 0; r < was.props.size(); ++r) {
            for (usize n = 0; n < now.props.size() && is[r] == k_none; ++n) {
                if (used[n] == 0 && alike(was.props[r], now.props[n])) is[r] = n, used[n] = 1;
            }
        }
    };
    match([](const world::RoadPropRule& a, const world::RoadPropRule& b) { return a == b; });
    match([](const world::RoadPropRule& a, const world::RoadPropRule& b) { return a.kit == b.kit && a.placing == b.placing; });
    const std::vector<world::RecipePathSample> line_was = world::recipe_path_spline(was.path), line_now = same_line ? line_was : world::recipe_path_spline(now.path);
    const auto ground = [&](double x, double z) { return terrain.height_at(x, z); };
    for (usize r = 0; r < was.props.size(); ++r) {
        if (is[r] == k_none) continue;
        const u32 rule = static_cast<u32>(is[r]);
        std::vector<world::RoadPropChange> changes;
        for (const world::RoadPropChange& c : was.prop_changes) {
            if (c.rule != r) continue;
            changes.push_back(c);
            changes.back().rule = rule;
        }
        if (changes.empty()) continue;
        if (same_line && was.props[r] == now.props[rule]) {
            out.insert(out.end(), changes.begin(), changes.end());
            continue;
        }
        world::RoadPropSpan only_was, only_now;
        only_was.only_rule = static_cast<u32>(r);
        only_now.only_rule = rule;
        const std::vector<world::RoadPropPlace> before = world::road_prop_places(line_was, was.props, {}, ground, {}, only_was);
        const std::vector<world::RoadPropPlace> after = world::road_prop_places(line_now, now.props, {}, ground, {}, only_now);
        std::unordered_map<u32, usize> by_slot;
        for (usize k = 0; k < before.size(); ++k) by_slot.emplace(before[k].slot, k);
        const double reach = std::max(4.0, 0.5 * static_cast<double>(now.props[rule].spacing));
        const auto square = [reach](double x, double z) {
            return world::CellCoord{static_cast<i32>(std::floor(x / reach)), static_cast<i32>(std::floor(z / reach))};
        };
        std::unordered_map<world::CellCoord, std::vector<usize>, world::CellCoordHash> near;
        for (usize k = 0; k < after.size(); ++k) near[square(after[k].x, after[k].z)].push_back(k);
        // Every change with every place it may go to, the nearest pairs taken first.
        struct Pair {
            double d2;
            usize change, place;
        };
        std::vector<Pair> pairs;
        std::vector<u8> gone(changes.size(), 0), taken(after.size(), 0);
        std::vector<usize> unknown;
        for (usize i = 0; i < changes.size(); ++i) {
            const auto found = by_slot.find(changes[i].slot);
            if (found == by_slot.end()) {
                unknown.push_back(i);
                continue;
            }
            const world::RoadPropPlace& at = before[found->second];
            const world::CellCoord mid = square(at.x, at.z);
            for (i32 z = mid.z - 1; z <= mid.z + 1; ++z) {
                for (i32 x = mid.x - 1; x <= mid.x + 1; ++x) {
                    const auto here = near.find({x, z});
                    if (here == near.end()) continue;
                    for (const usize k : here->second) {
                        // (Its own side: a rail over the road is another one.)
                        if (after[k].left != at.left) continue;
                        const double d2 = squared(after[k].x - at.x) + squared(after[k].z - at.z);
                        if (d2 <= squared(reach)) pairs.push_back({d2, i, k});
                    }
                }
            }
        }
        std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
            return a.d2 != b.d2 ? a.d2 < b.d2 : a.change != b.change ? a.change < b.change : a.place < b.place;
        });
        std::unordered_set<u32> slots;
        for (const Pair& p : pairs) {
            if (gone[p.change] != 0 || taken[p.place] != 0) continue;
            gone[p.change] = taken[p.place] = 1;
            changes[p.change].slot = after[p.place].slot;
            slots.insert(changes[p.change].slot);
            out.push_back(changes[p.change]);
        }
        // (Where its place cannot be told, a rail at a drop whose ground is not loaded, it stays the change of its slot;
        // one that names no place does nothing.)
        for (const usize i : unknown) {
            if (slots.insert(changes[i].slot).second) out.push_back(changes[i]);
        }
    }
    return out;
}

std::optional<PathHit> PathPicker::pick(const world::Scene& scene, const Ray& ray, double max_distance, double margin) {
    const std::vector<world::RecipeStep>& steps = scene.recipe.steps;
    if (std::none_of(steps.begin(), steps.end(), [](const world::RecipeStep& s) { return s.kind == world::RecipeStepKind::path && s.enabled; })) {
        return std::nullopt;
    }
    const std::optional<DVec3> ground = terrain_ray_hit(scene.terrain, ray.origin, ray.direction, max_distance);
    if (!ground) return std::nullopt;
    m_lines.resize(steps.size());
    for (usize k = 0; k < steps.size(); ++k) {
        const world::RecipeStep& s = steps[k];
        Line& line = m_lines[k];
        if (s.kind != world::RecipeStepKind::path || !s.enabled) {
            line = {};
            continue;
        }
        if (line.points == s.path) continue;
        // (Its line worked out only for a road that comes near: hundreds of them at once were a hitch.)
        if (!may_pass(s.path, ground->x, ground->z, margin)) {
            line = {};
            continue;
        }
        line.points = s.path;
        line.samples = world::recipe_path_spline(s.path);
        line.runs.clear();
        for (usize i = 0; i + 1 < line.samples.size(); i += k_run) {
            Line::Box box{1e300, 1e300, -1e300, -1e300};
            for (usize j = i; j < line.samples.size() && j <= i + k_run; ++j) {
                const world::RecipePathSample& p = line.samples[j];
                const double half = 0.5 * static_cast<double>(p.width);
                box = {std::min(box.x0, p.x - half), std::min(box.z0, p.z - half), std::max(box.x1, p.x + half), std::max(box.z1, p.z + half)};
            }
            line.runs.push_back(box);
        }
    }
    std::optional<PathHit> best;
    double best_share = 0.0;
    for (usize k = 0; k < m_lines.size(); ++k) {
        const Line& line = m_lines[k];
        for (usize r = 0; r < line.runs.size(); ++r) {
            const Line::Box& b = line.runs[r];
            if (ground->x < b.x0 - margin || ground->x > b.x1 + margin || ground->z < b.z0 - margin || ground->z > b.z1 + margin) continue;
            for (usize i = r * k_run; i + 1 < line.samples.size() && i < (r + 1) * k_run; ++i) {
                const world::RecipePathSample &a = line.samples[i], &c = line.samples[i + 1];
                const double dx = c.x - a.x, dz = c.z - a.z, len2 = dx * dx + dz * dz;
                const double t = len2 > 0.0 ? std::clamp(((ground->x - a.x) * dx + (ground->z - a.z) * dz) / len2, 0.0, 1.0) : 0.0;
                const double aside = std::hypot(ground->x - (a.x + dx * t), ground->z - (a.z + dz * t));
                const double half = 0.5 * (static_cast<double>(a.width) + (static_cast<double>(c.width) - static_cast<double>(a.width)) * t) + margin;
                if (aside > half) continue;
                const double share = aside / half;
                if (best && share >= best_share) continue;
                best_share = share;
                best = PathHit{k, a.along + (c.along - a.along) * t, aside, length(*ground - ray.origin), *ground};
            }
        }
    }
    return best;
}

std::string road_prop_name(std::string_view road, u32 rule, u32 slot) {
    return std::string(road) + " / " + std::to_string(rule) + " / " + std::to_string(slot);
}

std::optional<RoadPropName> read_road_prop_name(std::string_view name) {
    // (From its end: a road's own name may hold slashes.)
    const auto number = [&name]() -> std::optional<u32> {
        const usize at = name.rfind(" / ");
        if (at == std::string_view::npos) return std::nullopt;
        const std::string_view digits = name.substr(at + 3);
        u32 value = 0;
        const auto [end, bad] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (digits.empty() || bad != std::errc{} || end != digits.data() + digits.size()) return std::nullopt;
        name = name.substr(0, at);
        return value;
    };
    const std::optional<u32> slot = number();
    const std::optional<u32> rule = slot ? number() : std::nullopt;
    if (!rule || name.empty()) return std::nullopt;
    return RoadPropName{std::string(name), *rule, *slot};
}

std::optional<RoadPropHit> pick_road_prop(const world::Scene& scene, const MeshLibrary* meshes, const RoadProps& props, const Ray& ray,
                                          double max_distance) {
    // Nothing is met past the ground.
    if (const auto ground = terrain_ray_hit(scene.terrain, ray.origin, ray.direction, max_distance)) {
        max_distance = std::min(max_distance, length(*ground - ray.origin) + 0.25);
    }
    // The cells along the ray, and those beside them (a prop leans over its cell's edge).
    std::vector<world::CellCoord> cells;
    const double size = world::k_cell_size;
    const double flat = std::hypot(static_cast<double>(ray.direction.x), static_cast<double>(ray.direction.z)) * max_distance;
    const usize marks = static_cast<usize>(std::ceil(flat / (0.5 * size))) + 1;
    for (usize i = 0; i <= marks; ++i) {
        const double t = max_distance * static_cast<double>(i) / static_cast<double>(marks);
        const i32 cx = static_cast<i32>(std::floor((ray.origin.x + static_cast<double>(ray.direction.x) * t) / size));
        const i32 cz = static_cast<i32>(std::floor((ray.origin.z + static_cast<double>(ray.direction.z) * t) / size));
        for (i32 z = -1; z <= 1; ++z) {
            for (i32 x = -1; x <= 1; ++x) {
                const world::CellCoord c{cx + x, cz + z};
                if (props.any(c) && std::find(cells.begin(), cells.end(), c) == cells.end()) cells.push_back(c);
            }
        }
    }
    std::optional<RoadPropHit> best;
    std::vector<const RoadProp*> here;
    std::vector<const RoadPropWire*> wires;
    KitPicker kits(scene, meshes);
    for (const world::CellCoord c : cells) {
        here.clear();
        wires.clear();
        props.on(c, here, wires);
        for (const RoadProp* p : here) {
            const std::optional<world::Transform> at = road_prop_transform(*p, scene.terrain);
            if (!at) continue;
            const std::optional<double> hit = kits.hit(props.kit_name(p->kit), *at, ray, best ? best->distance : max_distance);
            if (!hit) continue;
            const std::optional<u32> step = props.step_of(p->path);
            if (step) best = RoadPropHit{*step, p->rule, p->slot, *hit, at->position};
        }
    }
    return best;
}

namespace {

Json path_named() {
    return {{"step", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_recipe_steps - 1},
                      {"description", "The path step's index in the ground recipe (get_ground_recipe)."}}},
            {"name", {{"type", "string"}, {"maxLength", world::k_max_recipe_name}, {"description", "Or the path's name."}}}};
}

// Runs set_ground_recipe's own work on `steps`, in this command's undo step.
CommandResult give(ai::CommandRegistry& registry, Json steps, CommandContext& context) {
    const ai::CommandDesc* set = registry.find("set_ground_recipe");
    if (set == nullptr) return CommandResult::failure("there is no set_ground_recipe");
    return set->run({{"steps", std::move(steps)}}, context);
}

// One step as set_ground_recipe takes it, its baked stretches left out; without `with_line`, a short line
// stands for its own (a long one is most of the text, and most changes are not of it). The props' changes by hand are
// left out too: give_step carries them over.
Json step_json(const world::RecipeStep& step, bool with_line = true) {
    world::GroundRecipe one;
    one.steps.push_back(step);
    one.steps[0].prop_changes.clear();
    if (!with_line) one.steps[0].path = {{0.0, 0.0, 8.0f}, {100.0, 0.0, 8.0f}};
    return Json::parse(world::save_ground_recipe(one, false))[0];
}

// Gives the recipe with step `k` as `step` (its baked stretches kept), its props' changes carried
// over to its new line. A change of its look alone is put in at once: the rest of the recipe is not read
// again, so a slider dragged costs one step's work however many roads there are. `line`: whether `step`
// holds its line (step_json); `changes`: whether it says itself what is changed of its props.
CommandResult give_step(ai::CommandRegistry& registry, EditorState& state, usize k, const Json& step, bool line, bool changes,
                        CommandContext& context) {
    world::GroundRecipe read;
    if (const auto bad = world::load_ground_recipe(Json::array({step}).dump(), read)) return CommandResult::failure(bad->message);
    const world::RecipeStep& was = state.scene.recipe.steps[k];
    world::RecipeStep now = std::move(read.steps[0]);
    now.baked = was.baked; // (shared, not copied)
    if (!line) now.path = was.path;
    // (The name it goes by stays its name, whatever becomes of the others.)
    if (now.name == was.name) now.name = path_names(state.scene.recipe)[k];
    if (!changes) now.prop_changes = carry_prop_changes(was, now, state.scene.terrain);
    if (const std::optional<std::string> bad = world::check_recipe_step(now)) return CommandResult::failure(*bad);
    if (world::recipe_steps_alike(was, now)) {
        put_path_step(state, context, k, std::move(now));
        return CommandResult::success();
    }
    Json steps = kept_steps_json(state.scene.recipe);
    steps[k] = step_json(now);
    if (!now.prop_changes.empty()) {
        world::GroundRecipe one;
        one.steps.push_back(now);
        steps[k]["prop_changes"] = std::move(Json::parse(world::save_ground_recipe(one, false))[0]["prop_changes"]);
    }
    if (!now.baked.empty()) steps[k]["baked_from"] = k;
    return give(registry, std::move(steps), context);
}

void add(ai::CommandRegistry& registry, ai::CommandDesc desc) {
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "road edit command could not be registered");
}

} // namespace

std::optional<world::RoadPropPlace> road_prop_stands(const world::Scene& scene, usize step, u32 rule, u32 slot) {
    if (step >= scene.recipe.steps.size()) return std::nullopt;
    const std::vector<world::RoadPropChange>& changes = scene.recipe.steps[step].prop_changes;
    const auto of_it = std::find_if(changes.begin(), changes.end(), [&](const world::RoadPropChange& c) { return c.rule == rule && c.slot == slot; });
    const std::span<const world::RoadPropChange> hand = of_it == changes.end() ? std::span<const world::RoadPropChange>() : std::span(&*of_it, 1);
    return rule_place(scene, step, rule, slot, hand);
}

void register_road_edit_commands(ai::CommandRegistry& registry, EditorState& state) {
    // (Named as in the step; null: automatic.)
    const auto setting = [](Json type, const char* about, Json more = Json::object()) {
        more["type"] = std::move(type);
        more["description"] = about;
        return more;
    };
    const auto number = [&](double low, double high, const char* about) {
        return setting({"number", "null"}, about, {{"minimum", low}, {"maximum", high}});
    };
    Json set_props = path_named();
    set_props["new_name"] = setting("string", "Another name for it (no other path's).", {{"minLength", 1}, {"maxLength", world::k_max_recipe_name}});
    set_props["enabled"] = setting({"boolean", "null"}, "False: kept, but not there.");
    set_props["surface"] = setting("string", "What lies on it.", {{"enum", {"plain", "trail", "road"}}});
    set_props["path"] = setting("array", "Its whole line, {x, z, width} each (one point: change_path_point).", {{"minItems", 2}, {"maxItems", world::k_max_recipe_path}});
    set_props["amount"] = number(0.01, 1.0, "The steepest grade it keeps, rise over run (default 0.1).");
    set_props["falloff"] = number(0.0, world::k_max_recipe_falloff, "Metres over which its ground blends into the land beside it.");
    set_props["layer"] = setting({"integer", "null"}, "The terrain layer painted over it (0: none).", {{"minimum", 0}, {"maximum", world::k_paintable_layers}});
    set_props["edge"] = number(0.0, world::k_max_path_edge, "Metres the paint fades over past its sides.");
    set_props["dip"] = number(0.0, world::k_max_path_dip, "Metres a trail is worn down in its middle.");
    set_props["wear"] = number(0.0, 1.0, "0 new to 1 worn out: a road's cracks, patches and potholes, a trail's ruts and mud holes.");
    set_props["wear_pictures"] = setting({"array", "null"}, "Your own pictures scattered with the wear (set_ground_recipe's).");
    set_props["props"] = setting({"array", "null"}, "The rules its roadside is placed by (set_ground_recipe's; dress_road puts a ready-made set on).");
    set_props["prop_changes"] = setting({"array", "null"}, "The props changed by hand (change_road_prop's); null: each is its rule's again.");
    set_props["road"] = setting({"object", "null"}, "A road's look: color, roughness, tiling, maps, soft_edge, puddles, snow_tracks, dry_roughness, image, image_way, image_flipped, image_length, clear_crossings (set_ground_recipe's), each null for automatic.");
    add(registry,
        {"set_path",
         "Changes one trail or road (a path step of the ground recipe): only the settings given, the rest as it is; null "
         "puts one back to its automatic value. The ground follows as with set_ground_recipe (and fails with \"loading "
         "ground\" as it does: give it again). Props changed by hand stay with the props nearest where they were when the "
         "line or a rule's spacing changes. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", set_props}},
         false,
         [&registry, &state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             Json set = args;
             set.erase("step");
             set.erase("name");
             if (set.empty()) return CommandResult::failure("give what to change");
             if (set.contains("new_name")) {
                 const std::vector<std::string> names = path_names(state.scene.recipe);
                 const std::string name = set["new_name"].get<std::string>();
                 for (usize i = 0; i < names.size(); ++i) {
                     if (i != *k && names[i] == name) return CommandResult::failure("another path is called \"" + name + "\"");
                 }
                 set.erase("new_name");
                 set["name"] = name;
             }
             const bool line = set.contains("path");
             Json step = step_json(state.scene.recipe.steps[*k], line);
             step.merge_patch(set);
             // (A plain path carries no roadside.)
             if (step.value("surface", Json("plain")) == Json("plain")) step.erase("props");
             if (!step.contains("props")) step.erase("prop_changes");
             return give_step(registry, state, *k, step, line, set.contains("prop_changes"), context);
         }});

    Json point_props = path_named();
    point_props["point"] = {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_recipe_path},
                            {"description", "The point's index along the path; with `do` add, the index the new one gets (the number of points: "
                                            "after the last)."}};
    point_props["do"] = {{"type", "string"}, {"enum", {"move", "add", "remove"}}, {"description", "Default move."}};
    point_props["x"] = {{"type", "number"}, {"minimum", -1e7}, {"maximum", 1e7}, {"description", "World metres."}};
    point_props["z"] = {{"type", "number"}, {"minimum", -1e7}, {"maximum", 1e7}, {"description", "World metres."}};
    point_props["width"] = {{"type", "number"}, {"minimum", 0.5}, {"maximum", world::k_max_recipe_path_width},
                            {"description", "The path's width there, metres (default as it was; a new point's, its neighbours')."}};
    add(registry,
        {"change_path_point",
         "Moves, adds or removes one point of a trail's or road's line (a path step of the ground recipe): the ground, the "
         "road, its wear and its roadside follow, and props changed by hand stay with the props nearest where they were. Fails with \"loading "
         "ground\" as set_ground_recipe does. Returns how many points the path has. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"point"}}, {"properties", point_props}},
         false,
         [&registry, &state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             Json step = step_json(state.scene.recipe.steps[*k], false);
             std::vector<world::RecipePathPoint> points = state.scene.recipe.steps[*k].path;
             const usize i = args["point"].get<usize>();
             const std::string what = args.value("do", std::string("move"));
             const bool placed = args.contains("x") && args.contains("z");
             if (args.contains("x") != args.contains("z")) return CommandResult::failure("give x and z together");
             if (what == "add") {
                 if (!placed) return CommandResult::failure("give x and z: where the point goes");
                 if (i > points.size()) return CommandResult::failure("the path has " + std::to_string(points.size()) + " points");
                 if (points.size() >= world::k_max_recipe_path) {
                     return CommandResult::failure("a path takes at most " + std::to_string(world::k_max_recipe_path) + " points");
                 }
                 const float before = points[i > 0 ? i - 1 : 0].width, after = points[std::min(i, points.size() - 1)].width;
                 world::RecipePathPoint p = points.front();
                 p.x = args["x"].get<double>();
                 p.z = args["z"].get<double>();
                 p.width = args.value("width", 0.5f * (before + after));
                 points.insert(points.begin() + static_cast<std::ptrdiff_t>(i), p);
             } else {
                 if (i >= points.size()) return CommandResult::failure("the path has " + std::to_string(points.size()) + " points");
                 if (what == "remove") {
                     if (placed || args.contains("width")) return CommandResult::failure("a point taken out has no x, z or width");
                     if (points.size() <= 2) return CommandResult::failure("a path needs 2 points: remove_path takes all of it away");
                     points.erase(points.begin() + static_cast<std::ptrdiff_t>(i));
                 } else {
                     if (!placed && !args.contains("width")) return CommandResult::failure("give x and z, or width");
                     if (placed) {
                         points[i].x = args["x"].get<double>();
                         points[i].z = args["z"].get<double>();
                     }
                     points[i].width = args.value("width", points[i].width);
                 }
             }
             Json path = Json::array();
             for (const world::RecipePathPoint& p : points) path.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}});
             step["path"] = std::move(path);
             CommandResult r = give_step(registry, state, *k, step, true, false, context);
             if (r.ok) r.value["points"] = points.size();
             return r;
         }});

    // One prop by its own name, where it should stand: change_road_prop says how far that is from its rule's place.
    const auto by_name = [&state](const Json& args, std::string& error) -> std::optional<std::pair<Json, world::RoadPropPlace>> {
        const std::optional<RoadPropName> p = read_road_prop_name(args["prop"].get<std::string>());
        if (!p) {
            error = "a prop is called by its road, rule and slot, as \"Road 2 / 0 / 14\"";
            return std::nullopt;
        }
        const std::optional<usize> k = named_path_step(state, {{"name", p->road}}, error);
        if (!k) return std::nullopt;
        // (As one changed by hand, by nothing: such a one is never left out.)
        world::RoadPropChange by_hand;
        by_hand.rule = p->rule;
        by_hand.slot = p->slot;
        if (const std::optional<world::RoadPropPlace> at = rule_place(state.scene, *k, p->rule, p->slot, {&by_hand, 1})) {
            return std::pair{Json{{"step", *k}, {"rule", p->rule}, {"slot", p->slot}}, *at};
        }
        error = "no such prop stands there (get_road_props lists them)";
        return std::nullopt;
    };
    const Json prop_name = {{"type", "string"}, {"minLength", 1}, {"maxLength", world::k_max_recipe_name + 32},
                            {"description", "The prop: its road's name, its rule and its slot, as \"Road 2 / 0 / 14\" (get_road_props)."}};
    add(registry,
        {"place_road_prop",
         "Stands one roadside prop somewhere else by hand (`position`, world metres; its height is the ground's) or turns it (`yaw`, degrees "
         "about up), the rest staying automatic: change_road_prop's change, said as a place. At most 64 m from where its rule has it. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"prop"}},
              {"properties", {{"prop", prop_name},
                              {"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}, {"items", {{"type", "number"}, {"minimum", -1e7}, {"maximum", 1e7}}}}},
                              {"yaw", {{"type", "number"}, {"minimum", -36000}, {"maximum", 36000}}}}}},
         false,
         [&registry, &state, by_name](const Json& args, CommandContext& context) {
             std::string error;
             const auto found = by_name(args, error);
             if (!found) return CommandResult::failure(error);
             if (!args.contains("position") && !args.contains("yaw")) return CommandResult::failure("give position or yaw");
             Json change = found->first;
             const world::RoadPropPlace& home = found->second;
             world::RoadPropChange now;
             bool changed = false;
             for (const world::RoadPropChange& c : state.scene.recipe.steps[change["step"].get<usize>()].prop_changes) {
                 if (c.rule == home.rule && c.slot == home.slot) now = c, changed = true;
             }
             if (args.contains("position")) {
                 const double dx = args["position"][0].get<double>() - home.x, dz = args["position"][2].get<double>() - home.z;
                 if (std::fabs(dx) > 64.0 || std::fabs(dz) > 64.0) return CommandResult::failure("a prop stays within 64 m of where its rule has it");
                 now.dx = static_cast<float>(dx);
                 now.dz = static_cast<float>(dz);
             }
             // (A prop's own yaw turns the other way about up.)
             if (args.contains("yaw")) {
                 now.turn = std::remainder(-degrees_to_radians(args["yaw"].get<float>()) - home.yaw, 6.2831853f);
             }
             // (Back where its rule has it, to a millimetre: automatic again, one taken away too.)
             if (std::fabs(now.dx) < 1e-3f && std::fabs(now.dz) < 1e-3f) now.dx = now.dz = 0.0f;
             if (std::fabs(now.turn) < 1e-4f) now.turn = 0.0f;
             if (now.dx == 0.0f && now.dz == 0.0f && now.turn == 0.0f && now.kit.empty()) {
                 if (!changed) return CommandResult::success();
                 change["reset"] = true;
                 return registry.find("change_road_prop")->run(change, context);
             }
             change["dx"] = now.dx;
             change["dz"] = now.dz;
             change["turn"] = now.turn;
             if (!now.kit.empty()) change["kit"] = now.kit;
             return registry.find("change_road_prop")->run(change, context);
         }});
    add(registry,
        {"remove_road_prop",
         "Takes one roadside prop away by hand (a gap in the rail, a pole taken out); the rest stay. Undoable; set_path with prop_changes "
         "null brings all of a road's back.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"prop"}}, {"properties", {{"prop", prop_name}}}},
         false,
         [&registry, by_name](const Json& args, CommandContext& context) {
             std::string error;
             const auto found = by_name(args, error);
             if (!found) return CommandResult::failure(error);
             Json change = found->first;
             change["removed"] = true;
             return registry.find("change_road_prop")->run(change, context);
         }});

    add(registry,
        {"remove_path",
         "Takes a trail or road (a path step) out of the ground recipe: its ground goes back, its road, wear and roadside go. Fails with "
         "\"loading ground\" as set_ground_recipe does. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", path_named()}},
         false,
         [&registry, &state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, args, error);
             if (!k) return CommandResult::failure(error);
             Json steps = kept_steps_json(state.scene.recipe);
             steps.erase(*k);
             return give(registry, std::move(steps), context);
         }});
    add(registry,
        {"copy_path",
         "Lays another trail or road like one there is (`of`: its name), `dx` and `dz` metres along: its line, look, wear and roadside, what was "
         "changed of its props by hand too; what was baked of it is not. `name`: the new one's. Fails with \"loading ground\" as "
         "set_ground_recipe does. Undoable.",
         Json{{"type", "object"}, {"additionalProperties", false}, {"required", {"of", "name", "dx", "dz"}},
              {"properties",
               {{"of", setting("string", "The one to copy.", {{"minLength", 1}, {"maxLength", world::k_max_recipe_name}})},
                {"name", setting("string", "The new one's name (no other path's).", {{"minLength", 1}, {"maxLength", world::k_max_recipe_name}})},
                {"dx", setting("number", "Metres along x.", {{"minimum", -1e6}, {"maximum", 1e6}})},
                {"dz", setting("number", "Metres along z.", {{"minimum", -1e6}, {"maximum", 1e6}})}}}},
         false,
         [&registry, &state](const Json& args, CommandContext& context) {
             std::string error;
             const std::optional<usize> k = named_path_step(state, {{"name", args["of"]}}, error);
             if (!k) return CommandResult::failure(error);
             const std::string name = args["name"].get<std::string>();
             const std::vector<std::string> names = path_names(state.scene.recipe);
             if (std::find(names.begin(), names.end(), name) != names.end()) return CommandResult::failure("there is a path named '" + name + "' already");
             if (state.scene.recipe.steps.size() >= world::k_max_recipe_steps) return CommandResult::failure("the ground recipe is full");
             world::GroundRecipe one;
             one.steps.push_back(state.scene.recipe.steps[*k]);
             world::RecipeStep& step = one.steps[0];
             step.name = name;
             step.baked = {};
             for (world::RecipePathPoint& p : step.path) {
                 p.x += args["dx"].get<double>();
                 p.z += args["dz"].get<double>();
             }
             Json steps = kept_steps_json(state.scene.recipe);
             steps.push_back(std::move(Json::parse(world::save_ground_recipe(one, false))[0]));
             return give(registry, std::move(steps), context);
         }});
}

} // namespace giant::editor
