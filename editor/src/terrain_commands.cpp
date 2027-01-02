// Terrain commands: making, shaping and reading the ground (world::Terrain).
// Every change is undoable; the tiles' meshes follow on worker threads
// (TerrainMeshes), so get_terrain says when they are all drawn.
#include "editor_commands.h"
#include "road_edit.h"
#include "material_maps.h"
#include "physics_state.h"
#include "terrain_meshes.h"
#include "ground_relief.h"
#include "ground_scan.h"
#include "road_meshes.h"
#include "road_scars.h"
#include "road_props.h"
#include "road_wear.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/core/log.h"
#include "giant/core/text.h"
#include "giant/texture/texture.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/recipe_channels.h"
#include "giant/world/recipe_footprint.h"
#include "giant/world/recipe_water.h"
#include "giant/world/height_map.h"
#include "giant/world/terrain_brush.h"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <fstream>
#include <limits>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::CellCoord;
using world::Terrain;

// Tiles one command may make or remove (64 x 64 cells: 4 km a side), and
// heights it may make (4096 tiles of 64 x 64; 1024 of 128 x 128): a
// command runs between frames, so this bounds its hitch.
constexpr usize k_max_tiles_per_command = 4096;
constexpr usize k_max_samples_per_command = 4096 * 64 * 64;
// Heights the whole terrain may hold (256 MB; the meshes take about as
// much again) until terrain streams with the world.
constexpr usize k_max_terrain_samples = 4 * k_max_samples_per_command;
constexpr usize k_max_points = 4096;

// Heights one set_ground_recipe may take through steps (each sample once a step that reaches its
// tile, in the list as it was and as it is): a few seconds' work at the worst. (Room for the
// most rain over the largest outline twice, a change to such a step: 2 x 69.5 million.)
constexpr usize k_max_recipe_work = 9 * k_max_samples_per_command;

// Every terrain edit is made to the ground as authored: dents pressed in
// while simulating are lifted for it (and its snapshots), and put back
// after on the tiles it left as they were (an edited tile loses its dents).
void add(ai::CommandRegistry& registry, EditorState& state, ai::CommandDesc desc) {
    if (!desc.read_only) {
        desc.run = [&state, run = std::move(desc.run)](const Json& args, CommandContext& context) {
            const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
            return run(args, context);
        };
    }
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "terrain command could not be registered");
}

// Tiles as they were (or will be), with their versions (Terrain::version:
// put back, a tile is again exactly what it was, so streaming sees a tile
// undone to what its file holds as unchanged): none means no tile.
struct TileState {
    CellCoord cell;
    std::optional<Terrain::Heights> heights;
    u64 version = 0;
    Terrain::Paint paint; // (empty: none)
    u64 paint_version = 0;
};
using TileStates = std::vector<TileState>;

// The workers big edits are spread over (with the calling thread): their
// own, made at the first big edit, all the machine's threads but two (the
// terrain meshes' two are busy building, oldest first, and a waiting
// thread would be handed their builds). None without the meshes (tests of
// the commands alone run on one thread).
JobSystem* edit_jobs(EditorState& state) {
    if (state.terrain_meshes == nullptr) return nullptr;
    if (state.edit_jobs == nullptr) {
        const u32 threads = std::thread::hardware_concurrency();
        state.edit_jobs = std::make_shared<JobSystem>(std::clamp<u32>(threads > 2 ? threads - 2 : 1, 2, 14));
    }
    return state.edit_jobs.get();
}

// Work over many tiles (64 and more) is spread over `jobs`; fewer are done here.
constexpr usize k_parallel_tiles = 64;

void for_tiles(JobSystem* jobs, usize count, const std::function<void(usize, usize)>& work) {
    if (jobs != nullptr && count >= k_parallel_tiles) {
        jobs->parallel_for(count, 16, work);
    } else {
        work(0, count);
    }
}

// What an undo step keeps of many tiles is freed a share a frame once the history lets go of
// it (EditorState::ground_trash: 4,096 tiles are 8,192 blocks, 200 MB).
std::shared_ptr<TileStates> keep(EditorState& state, TileStates states) {
    if (states.size() < k_parallel_tiles) return std::make_shared<TileStates>(std::move(states));
    return std::shared_ptr<TileStates>(
        new TileStates(std::move(states)), [bin = std::weak_ptr<FreeInShares>(state.ground_trash)](TileStates* held) {
            const std::unique_ptr<TileStates> own(held);
            if (const std::shared_ptr<FreeInShares> to = bin.lock(); to && to->waiting() < FreeInShares::k_most) {
                for (TileState& s : *own) {
                    if (s.heights && s.heights->capacity() != 0) to->heights.push_back(std::move(*s.heights));
                    if (s.paint.capacity() != 0) to->paint.push_back(std::move(s.paint));
                }
            }
        });
}

// Takes the tiles of `cells` out of the terrain with what they held (heights, paint and their
// versions), moved: no copy made and nothing freed.
TileStates take_tiles(Terrain& t, const std::vector<CellCoord>& cells) {
    TileStates held(cells.size());
    for (usize k = 0; k < cells.size(); ++k) {
        const CellCoord c = cells[k];
        TileState& s = held[k];
        s.cell = c;
        s.version = t.version(c);
        s.paint_version = t.paint_version(c);
        s.paint = t.take_paint(c);
        s.heights = t.remove(c);
    }
    return held;
}

// (The copies are most of a big edit's time on one thread: 4,096 tiles are 67 MB of heights.)
TileStates snapshot(const Terrain& t, const std::vector<CellCoord>& cells, JobSystem* jobs = nullptr) {
    TileStates out(cells.size());
    for_tiles(jobs, cells.size(), [&](usize begin, usize end) {
        for (usize k = begin; k < end; ++k) {
            const CellCoord c = cells[k];
            const Terrain::Heights* h = t.find(c);
            const Terrain::Paint* p = t.paint(c);
            out[k] = {c, h != nullptr ? std::optional<Terrain::Heights>(*h) : std::nullopt, t.version(c),
                      p != nullptr ? *p : Terrain::Paint{}, t.paint_version(c)};
        }
    });
    return out;
}

// Puts the tiles back as `states` says. Tiles of another spacing than the
// terrain's (streaming gives an empty terrain its world's spacing outside
// the history) take theirs back when the terrain is empty, and are skipped
// otherwise (logged), never asserted on.
void put_back(Terrain& t, const TileStates& states, JobSystem* jobs = nullptr) {
    for (const TileState& s : states) {
        if (!s.heights) t.remove(s.cell);
    }
    // The heights to put back, copied on the workers too (the copies are most of a big undo).
    std::vector<Terrain::Heights> copies(states.size());
    if (jobs != nullptr && states.size() >= k_parallel_tiles) {
        const usize n = t.samples();
        for_tiles(jobs, states.size(), [&](usize begin, usize end) {
            for (usize k = begin; k < end; ++k) {
                const TileState& s = states[k];
                if (s.heights && s.heights->size() == n * n && (std::as_const(t).version(s.cell) != s.version || s.version == 0)) {
                    copies[k] = *s.heights;
                }
            }
        });
    }
    for (usize k = 0; k < states.size(); ++k) {
        const auto& [cell, heights, version, paint, paint_version] = states[k];
        if (!heights) continue;
        const usize n = t.samples();
        if (heights->size() != n * n) {
            const auto side = static_cast<u32>(std::lround(std::sqrt(static_cast<double>(heights->size()))));
            if (!t.empty() || !t.set_samples(side) || heights->size() != usize{side} * side) {
                log_warning("terrain", "undo: tile [" + std::to_string(cell.x) + ", " + std::to_string(cell.z) +
                                           "] is " + std::to_string(side) + " samples a side and the terrain " +
                                           std::to_string(n) + ": not put back");
                continue;
            }
        }
        // The same heights as now (a paint stroke's undo): left as they
        // are, so the meshes are not made again.
        if (t.version(cell) != version || version == 0) {
            t.restore(cell, !copies[k].empty() ? std::move(copies[k]) : Terrain::Heights(*heights), version);
        }
        if (t.paint_version(cell) != paint_version || paint_version == 0) {
            if (paint.empty() || paint.size() == usize{t.samples()} * t.samples() * world::k_paint_channels) {
                t.restore_paint(cell, paint, paint_version);
            }
        }
    }
}

// Refused when a cell the command would change has ground in the open
// world's files that is not loaded (WorldStreaming::ground_on_disk).
std::optional<std::string> ground_not_loaded(const EditorState& state, const std::vector<CellCoord>& cells) {
    if (state.world == nullptr || !state.world->active(state.scene_generation)) {
        return std::nullopt;
    }
    for (const CellCoord c : cells) {
        if (state.world->ground_on_disk(c)) {
            return "cell [" + std::to_string(c.x) + ", " + std::to_string(c.z) +
                   "] has ground saved in the open world that is not loaded yet: bring the camera near it "
                   "(get_world shows loading), or leave it out of the area";
        }
    }
    return std::nullopt;
}

// What a change to the ground puts back (Change::kept): the tiles, each with the samples a side it had.
struct KeptGround {
    std::shared_ptr<TileStates> tiles;
    u32 samples = 0;
    std::unordered_set<CellCoord, world::CellCoordHash> cells;
};

// A change that keeps whole tiles: done by the command again where a game has changed the ground too. Those
// a game makes join the one before, which takes the tiles it had not (`same_samples`: neither changes them).
ai::Change ground_change(EditorState& state, std::shared_ptr<TileStates> tiles, bool same_samples, std::function<void()> undo,
                         std::function<void()> redo) {
    ai::Change change = again_change(state, std::move(undo), std::move(redo));
    change.part = "ground";
    if (!same_samples || tiles == nullptr) return change;
    auto kept = std::make_shared<KeptGround>();
    for (const TileState& s : *tiles) kept->cells.insert(s.cell);
    kept->tiles = std::move(tiles);
    kept->samples = state.scene.terrain.samples();
    change.kept = std::move(kept);
    change.join = [](void* earlier, void* later) {
        KeptGround& to = *static_cast<KeptGround*>(earlier);
        KeptGround& from = *static_cast<KeptGround*>(later);
        if (to.samples != from.samples) return false;
        for (TileState& s : *from.tiles)
            if (to.cells.insert(s.cell).second) to.tiles->push_back(std::move(s));
        return true;
    };
    return change;
}

// Records `before` -> `after` (with the sample spacing each side had).
void record(EditorState& state, CommandContext& context, std::shared_ptr<TileStates> before,
            std::shared_ptr<const TileStates> after, u32 samples_before, u32 samples_after) {
    context.record(ground_change(
        state, before, samples_before == samples_after,
        [&state, before, samples_before] {
            put_back(state.scene.terrain, *before, edit_jobs(state));
            if (state.scene.terrain.empty()) state.scene.terrain.set_samples(samples_before);
        },
        [&state, after, samples_after] {
            // Spacing first: it can change only while there are no tiles,
            // which is how the change was made.
            state.scene.terrain.set_samples(samples_after);
            put_back(state.scene.terrain, *after, edit_jobs(state));
        }));
}

// Records a step whose `after` is the terrain as the command left it: taken only when the step
// is undone (undo runs only on the state after the step), so a big command makes no second
// copy of the ground it has just made.
void record_from(EditorState& state, CommandContext& context, std::shared_ptr<TileStates> before,
                 u32 samples_before, u32 samples_after) {
    auto after = std::make_shared<std::shared_ptr<const TileStates>>();
    context.record(ground_change(
        state, before, samples_before == samples_after,
        [&state, before, after, samples_before] {
            std::vector<CellCoord> cells;
            cells.reserve(before->size());
            for (const TileState& s : *before) cells.push_back(s.cell);
            *after = keep(state, snapshot(state.scene.terrain, cells, edit_jobs(state)));
            put_back(state.scene.terrain, *before, edit_jobs(state));
            if (state.scene.terrain.empty()) state.scene.terrain.set_samples(samples_before);
        },
        [&state, after, samples_after] {
            state.scene.terrain.set_samples(samples_after);
            if (*after != nullptr) put_back(state.scene.terrain, **after, edit_jobs(state));
        }));
}

// The cells an area of ground touches: [from, to] in metres, x and z.
struct Area {
    CellCoord first;
    CellCoord last;
    usize count() const {
        return static_cast<usize>(i64{last.x} - first.x + 1) * static_cast<usize>(i64{last.z} - first.z + 1);
    }
};

std::optional<Area> area_of(const Json& from, const Json& to, std::string& error) {
    const double x0 = std::min(from[0].get<double>(), to[0].get<double>());
    const double x1 = std::max(from[0].get<double>(), to[0].get<double>());
    const double z0 = std::min(from[1].get<double>(), to[1].get<double>());
    const double z1 = std::max(from[1].get<double>(), to[1].get<double>());
    Area a{world::cell_of({x0, 0.0, z0}), world::cell_of({x1, 0.0, z1})};
    // A `to` on a cell's edge does not reach into the next cell.
    if (x1 > x0 && x1 == a.last.x * world::k_cell_size) --a.last.x;
    if (z1 > z0 && z1 == a.last.z * world::k_cell_size) --a.last.z;
    if (a.count() > k_max_tiles_per_command) {
        error = "the area covers " + std::to_string(a.count()) + " cells of 64 m; at most " +
                std::to_string(k_max_tiles_per_command) + " a command (4 km by 4 km): split it";
        return std::nullopt;
    }
    return a;
}

std::vector<CellCoord> cells_in(const Area& a) {
    std::vector<CellCoord> out;
    out.reserve(a.count());
    for (i32 z = a.first.z;; ++z) {
        for (i32 x = a.first.x;; ++x) {
            out.push_back({x, z});
            if (x == a.last.x) break;
        }
        if (z == a.last.z) break;
    }
    return out;
}

Json cell_json(CellCoord c) { return Json::array({c.x, c.z}); }

// The ground's tiles held loaded would take more of the computer's memory than it can give: refused
// before the machine runs out (the landscape stress test's 8 km of ground was 20 GB and rising when
// stopped). None where the machine's memory is not known.
std::optional<std::string> ground_over_memory(const EditorState& state, usize tiles, usize samples) {
    const bool coarse = state.terrain_meshes == nullptr || state.terrain_meshes->coarse_far;
    const u32 n = static_cast<u32>(samples);
    const u64 needs = terrain_memory(tiles, n, coarse);
    if (state.machine_memory == 0 || needs <= state.machine_memory / 2) return std::nullopt;
    const auto gb = [](u64 bytes) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f", static_cast<double>(bytes) / static_cast<double>(u64{1} << 30));
        return std::string(text);
    };
    // (The most that fit: the memory only grows with the tiles.)
    usize most = 0;
    for (usize step = usize{1} << 20; step > 0; step /= 2) {
        if (terrain_memory(most + step, n, coarse) <= state.machine_memory / 2) most += step;
    }
    return "the terrain would hold " + std::to_string(tiles) + " tiles loaded at once, about " + gb(needs) +
           " GB of memory; this machine has " + gb(state.machine_memory) + " GB (at most half for the ground: " +
           std::to_string(most) + " tiles of " + std::to_string(samples) +
           " samples). A world this size is an open world (open_world): it keeps only the ground near the camera loaded";
}

Json point_schema(const char* description) {
    return {{"type", "array"},
            {"items", {{"type", "number"}, {"minimum", -1e8}, {"maximum", 1e8}}},
            {"minItems", 2},
            {"maxItems", 2},
            {"description", description}};
}

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

Json hills_schema() {
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"base", number(-5000, 5000, "Average height, metres. Default 0.")},
              {"amplitude", number(0, 5000, "The most the hills rise above or dip below base, metres. Default 20.")},
              {"size", number(1, 100000, "Width of the biggest hills, metres. Default 400.")},
              {"octaves", {{"type", "integer"}, {"minimum", 1}, {"maximum", 8},
                           {"description", "Layers of detail, each half as big and high. Default 4."}}},
              {"seed", {{"type", "integer"}, {"minimum", 0}, {"maximum", 4294967295.0},
                        {"description", "Varies the hills. Default 0."}}}}},
            {"description", "Rolling hills from fractal noise (the same settings give the same ground "
                            "anywhere). Left out: flat ground at `height`."}};
}

Json maps_json(const world::MaterialMaps& maps) {
    Json out = Json::object();
    if (!maps.base_color.empty()) out["base_color"] = maps.base_color;
    if (!maps.normal.empty()) out["normal"] = maps.normal;
    if (!maps.roughness_metal.empty()) out["roughness_metal"] = maps.roughness_metal;
    if (!maps.roughness.empty()) out["roughness"] = maps.roughness;
    if (!maps.occlusion.empty()) out["occlusion"] = maps.occlusion;
    if (maps.normal_green_down) out["normal_green_down"] = true;
    return out;
}

Json layer_json(const world::TerrainLayer& l) {
    return {{"base_color", Json::array({l.base_color.x, l.base_color.y, l.base_color.z})},
            {"roughness", l.roughness},
            {"maps", maps_json(l.maps)},
            {"tiling", l.tiling},
            {"far_tiling", l.far_tiling},
            {"patches", l.patches},
            {"mud", l.mud >= 0.0f ? Json(l.mud) : Json(nullptr)},
            {"min_slope", l.min_slope},
            {"max_slope", l.max_slope},
            {"slope_blend", l.slope_blend},
            {"min_height", l.min_height},
            {"max_height", l.max_height},
            {"height_blend", l.height_blend},
            {"relief_map", l.relief_map},
            {"relief", l.relief},
            {"ground", world::to_string(l.ground)},
            {"ground_found", world::to_string(world::ground_kind_of(l))}};
}

Json material_json(const world::TerrainMaterial& m) {
    Json layers = Json::array();
    for (const world::TerrainLayer& l : m.layers) layers.push_back(layer_json(l));
    return {{"base_color", Json::array({m.base_color.x, m.base_color.y, m.base_color.z})},
            {"roughness", m.roughness},
            {"layers", std::move(layers)}};
}

Json layer_schema() {
    // The maps a layer uses (the ground is not metal, and has no holes).
    Json maps = maps_schema();
    maps["properties"].erase("metallic");
    maps["properties"].erase("opacity");
    maps["properties"].erase("emissive");
    maps["properties"].erase("through");
    maps["properties"].erase("shade");
    maps["properties"].erase("normal_second");
    maps["properties"].erase("normal_second_strength");
    maps["properties"]["roughness"]["description"] =
        "A grey roughness image of its own (as ground scans ship: ..._Roughness.jpg), multiplying roughness. Read "
        "where there is no roughness_metal.";
    maps["properties"]["occlusion"]["description"] =
        "A grey ambient occlusion image (as ground scans ship: ..._AO.jpg): the hollows between the stones take less "
        "of the sky's and bounced light, not the sun's. Cooked into the roughness texture (no extra texture read).";
    maps["description"] = "Image files mapped by world position every `tiling` metres (from above, and "
                          "from the sides where steep). Paths from the editor's working folder; \"\" "
                          "removes one. roughness_metal's green (roughness) multiplies roughness; its "
                          "metal is ignored (the ground is not metal). A scan's separate roughness and "
                          "occlusion images go in `roughness` and `occlusion`.";
    const Json colour{{"type", "array"},
                      {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                      {"minItems", 3},
                      {"maxItems", 3},
                      {"description", "Linear RGB, multiplying the colour image (set [1, 1, 1] to show it as painted)."}};
    const double h = world::k_max_terrain_layer_height;
    return {{"type", "object"},
            {"additionalProperties", false},
            {"properties",
             {{"base_color", colour},
              {"roughness", number(0, 1, "0 mirror to 1 matte; multiplies the roughness image.")},
              {"maps", std::move(maps)},
              {"tiling", number(0.05, 1000, // world::k_min_terrain_tiling, k_max_terrain_tiling (as typed)
                                "Metres one repeat of the images covers. Default 4.")},
              {"far_tiling", number(1, world::k_max_terrain_far_tiling,
                                    "Far off, where a repeat of the images is only a few dozen pixels across and their grid "
                                    "would show over a hillside, they are mapped this many times larger and turned (and that many "
                                    "times again farther still), one size fading into the next. 2 at least; 1 (or under 1.5): "
                                    "never. Default 5.")},
              {"mud", {{"type", {"number", "null"}},
                       {"minimum", 0},
                       {"maximum", 1},
                       {"description", "How muddy it gets as rain soaks it: 0 never (rock, paving) to 1 dark and slick (bare soil). "
                                       "Null (the default): automatic, 1 for a layer a trail is painted with, else 0."}}},
              {"patches", {{"type", "boolean"},
                           {"description",
                            "Near by, the images lie in irregular patches about a repeat across: turned and moved, one of "
                            "sixteen ways, from one to the next, so the same stone does not stand in rows (the relief follows). "
                            "False for a pattern with a direction (wind ripples in snow or sand, paving). Only with far "
                            "tiling on. Default true."}}},
              {"min_slope", number(0, 90, "Lies where the ground is at least this steep, degrees from level. Default 0.")},
              {"max_slope", number(0, 90, "And at most this steep. Default 90.")},
              {"slope_blend", number(0, 90, "Degrees over which it fades in at the slope band's edges. Default 5.")},
              {"min_height", number(-h, h, "Lies where the ground is at least this high, metres above 0. Default -10000.")},
              {"max_height", number(-h, h, "And at most this high. Default 10000.")},
              {"height_blend", number(0, h, "Metres over which it fades in at the height band's edges. Default 10.")},
              {"relief_map",
               {{"type", "string"},
                {"description", "A height image (its red; mid grey is level; PNG or JPEG) mapped like the others: near the "
                                "camera the ground's mesh is pushed up and down by it where the layer lies, so stones "
                                "stand up with a true outline and real shadows. \"\" for none. A missing file is refused."}}},
              {"relief", number(0, world::k_max_terrain_relief,
                                "Metres from the relief image's darkest to its brightest (beach rocks: 0.1 to 0.3). "
                                "Default 0: none.")},
              {"ground",
               {{"type", "string"},
                {"enum", {"automatic", "rock", "gravel", "dirt", "grass", "sand", "mud", "snow"}},
                {"description", "What the ground is to a foot pressed into it: how deep footprints sink (snow deepest, "
                                "then mud, sand, dirt, grass, gravel; rock takes none), the rim pushed up round them "
                                "(mud's highest) and how soft their edges are (sand's softest). Default automatic: "
                                "from the words of the images' file names (snow, ice; concrete, brick; mud, clay; "
                                "gravel, pebbles; sand, beach; rock, stone; grass, moss; dirt, soil), else a layer "
                                "with no images that is pale grey is snow, else dirt (shown as ground_found). The weather "
                                "adds its own on top (wet ground turns to mud, lying snow to snow)."}}},
              {"ground_found",
               {{"type", "string"},
                {"description", "Read only (get_terrain shows it; ignored here, so layers read can be sent back as they "
                                "are): the ground automatic found, or the one set."}}}}}};
}

// Lowest and highest height of the tiles in `cells` that exist.
Json height_range(const Terrain& t, const std::vector<CellCoord>& cells, JobSystem* jobs = nullptr) {
    float lo = std::numeric_limits<float>::max();
    float hi = std::numeric_limits<float>::lowest();
    std::mutex mutex;
    for_tiles(jobs, cells.size(), [&](usize begin, usize end) {
        float low = std::numeric_limits<float>::max();
        float high = std::numeric_limits<float>::lowest();
        for (usize k = begin; k < end; ++k) {
            if (const Terrain::Heights* h = t.find(cells[k])) {
                for (const float v : *h) { // (a hole's NaN counts for neither)
                    if (v < low) low = v;
                    if (v > high) high = v;
                }
            }
        }
        const std::lock_guard lock(mutex);
        lo = std::min(lo, low);
        hi = std::max(hi, high);
    });
    if (lo > hi) return nullptr;
    return {{"lowest", lo}, {"highest", hi}};
}

// A sculpt command's limits: the cells its stroke reaches, its dabs, and
// the samples its dabs reach in all (each dab's square), so one call is a
// bounded hitch (the brush tool keeps its radius to 128 samples, so a
// frame's dab is well under a millisecond's work at 64 samples a tile).
constexpr usize k_max_stroke_cells = 4096;
constexpr usize k_max_stroke_dabs = 65536;
constexpr double k_max_stroke_samples = static_cast<double>(k_max_samples_per_command);

// One undo step of strokes (a drag, its calls merged): the tiles as they
// were before its first change, and as they were when it was undone (for
// redo), so a long drag holds one copy per tile it touched, not one a call.
struct SculptStroke {
    u64 group = 0; // its merge group
    TileStates before;
    std::unordered_set<CellCoord, world::CellCoordHash> cells;
    TileStates after;
};

// One call of a brush stroke (sculpt_terrain, paint_terrain): dabs it
// with `dab` over the tiles loaded, as one undo step with the calls of the
// same drag (`stroke`: the newest step's).
CommandResult stroke_step(EditorState& state, CommandContext& context, std::shared_ptr<SculptStroke>& stroke,
                          const world::Brush& brush, const std::vector<world::GroundPoint>& dabs,
                          const std::function<void(const world::GroundPoint&, std::vector<CellCoord>&)>& dab,
                          bool heights, bool erase = false) {
    Terrain& t = state.scene.terrain;
    // The cells the stroke reaches.
    std::unordered_set<CellCoord, world::CellCoordHash> reach;
    for (const world::GroundPoint& d : dabs) {
        const CellCoord lo = world::cell_of({d.x - brush.radius, 0.0, d.z - brush.radius});
        const CellCoord hi = world::cell_of({d.x + brush.radius, 0.0, d.z + brush.radius});
        for (i64 z = lo.z; z <= hi.z; ++z) {
            for (i64 x = lo.x; x <= hi.x; ++x) {
                reach.insert({static_cast<i32>(x), static_cast<i32>(z)});
                if (reach.size() > k_max_stroke_cells) {
                    return CommandResult::failure(
                        "the stroke reaches over " + std::to_string(k_max_stroke_cells) +
                        " cells of 64 m: a smaller radius or a shorter stroke a call");
                }
            }
        }
    }
    // Ground saved in an open world but not loaded has no tile here,
    // so the brush leaves it as it is (the stroke goes on over the
    // ground that is loaded).
    usize not_loaded = 0;
    if (state.world != nullptr && state.world->active(state.scene_generation)) {
        for (const CellCoord c : reach) not_loaded += state.world->ground_on_disk(c) ? usize{1} : usize{0};
    }
    // One copy per tile a step: a run joining a stroke's step adds
    // only tiles it had not changed yet.
    const bool joins =
        context.merging() && !context.game_between() && stroke != nullptr && stroke->group == context.merge_group();
    if (!joins) {
        stroke = std::make_shared<SculptStroke>();
        stroke->group = context.merge_group();
    }
    std::vector<CellCoord> fresh;
    for (const CellCoord c : reach) {
        if (t.find(c) != nullptr && !stroke->cells.contains(c)) fresh.push_back(c);
    }
    TileStates before = snapshot(t, fresh, edit_jobs(state));
    std::vector<CellCoord> changed;
    for (const world::GroundPoint& d : dabs) dab(d, changed);
    std::sort(changed.begin(), changed.end(), [](CellCoord a, CellCoord b) {
        return a.z != b.z ? a.z < b.z : a.x < b.x;
    });
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
    // Paint erased to nothing is no paint (checked once a call: it reads whole tiles).
    if (erase) world::drop_empty_paint(t, changed);
    const usize steps_before = stroke->before.size();
    for (TileState& s : before) {
        if (std::binary_search(changed.begin(), changed.end(), s.cell, [](CellCoord a, CellCoord b) {
                return a.z != b.z ? a.z < b.z : a.x < b.x;
            })) {
            stroke->cells.insert(s.cell);
            stroke->before.push_back(std::move(s));
        }
    }
    if (!joins && steps_before == 0 && !stroke->before.empty()) {
        // The step's one change: undo keeps the tiles as they are
        // then for redo (undo runs only on the state after the step).
        std::shared_ptr<SculptStroke> step = stroke;
        context.record(ground_change(
            state, std::shared_ptr<TileStates>(step, &step->before), true,
            [&state, step] {
                std::vector<CellCoord> cells;
                cells.reserve(step->before.size());
                for (const TileState& s : step->before) cells.push_back(s.cell);
                step->after = snapshot(state.scene.terrain, cells, edit_jobs(state));
                put_back(state.scene.terrain, step->before, edit_jobs(state));
            },
            [&state, step] { put_back(state.scene.terrain, step->after, edit_jobs(state)); }));
    } else if (!joins) {
        stroke.reset(); // nothing changed: no step
    }
    Json out = {{"dabs", dabs.size()}, {"tiles_changed", changed.size()}};
    if (not_loaded > 0) out["cells_not_loaded"] = not_loaded;
    if (heights) out["heights"] = height_range(t, changed, edit_jobs(state));
    return CommandResult::success(std::move(out));
}

world::BrushOp brush_op(const std::string& name) {
    if (name == "lower") return world::BrushOp::lower;
    if (name == "smooth") return world::BrushOp::smooth;
    if (name == "flatten") return world::BrushOp::flatten;
    if (name == "hole") return world::BrushOp::hole;
    if (name == "fill") return world::BrushOp::fill;
    return world::BrushOp::raise;
}

std::optional<std::vector<u8>> read_bytes(const std::filesystem::path& path, std::string& error) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "could not open " + path_to_utf8(path);
        return std::nullopt;
    }
    if (size > (usize{1} << 30)) {
        error = path_to_utf8(path) + " is over 1 GB";
        return std::nullopt;
    }
    std::vector<u8> bytes(static_cast<usize>(size));
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        error = "could not read " + path_to_utf8(path);
        return std::nullopt;
    }
    return bytes;
}

// A file's bytes with none zeroed first (a big height map: 134 MB for 8k).
struct FileBytes {
    std::unique_ptr<u8[]> data;
    usize size = 0;
    std::span<const u8> span() const { return {data.get(), size}; }
};
std::optional<FileBytes> read_file_bytes(const std::filesystem::path& path, std::string& error) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "could not open " + path_to_utf8(path);
        return std::nullopt;
    }
    if (size > (usize{1} << 30)) {
        error = path_to_utf8(path) + " is over 1 GB";
        return std::nullopt;
    }
    FileBytes bytes;
    bytes.size = static_cast<usize>(size);
    bytes.data = std::make_unique_for_overwrite<u8[]>(std::max<usize>(bytes.size, 1));
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(bytes.data.get()), static_cast<std::streamsize>(bytes.size));
    if (!file) {
        error = "could not read " + path_to_utf8(path);
        return std::nullopt;
    }
    return bytes;
}

bool raw_extension(const std::filesystem::path& path) {
    std::string extension = path_to_utf8(path.extension());
    for (char& c : extension) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return extension == ".r16" || extension == ".raw";
}

// A height map file: .r16, .raw and .pgm (world::read_height_map), and .png (8 or 16 bits; a
// colour image's grey).
std::optional<std::string> read_height_map_file(const std::filesystem::path& path, world::HeightMap& map,
                                                JobSystem* jobs = nullptr) {
    std::string error;
    const auto bytes = read_bytes(path, error);
    if (!bytes) return error;
    std::string extension = path_to_utf8(path.extension());
    for (char& c : extension) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (extension != ".png" && extension != ".r16" && extension != ".raw" && extension != ".pgm") {
        return path_to_utf8(path) + ": height maps are .png (8 or 16 bit), .r16 or .raw (16-bit, square) or .pgm files";
    }
    if (extension == ".png") {
        texture::Grey16 image;
        if (!texture::decode_grey16(*bytes, image, error)) return path_to_utf8(path) + ": " + error;
        if (image.width < 2 || image.height < 2) return path_to_utf8(path) + ": a height map is 2 samples a side or more";
        map.width = image.width;
        map.height = image.height;
        map.values.resize(image.levels.size());
        for (usize i = 0; i < image.levels.size(); ++i) map.values[i] = static_cast<float>(image.levels[i]) / 65535.0f;
        return std::nullopt;
    }
    if (auto bad = world::read_height_map(*bytes, extension, map, jobs)) return path_to_utf8(path) + ": " + *bad;
    return std::nullopt;
}

// The height maps the ground was last made with, by the file the recipe
// names: the recipe as it was is worked out with these, so a map changed on
// disk moves the ground by the difference.
// Forgotten with the scene: kept by the scene's generation, so a scene come back to by undo has its own.
using RecipeMapFiles = std::unordered_map<std::string, std::shared_ptr<const world::HeightMap>>;
// The rivers, paths and erode steps of the recipe as it was at the last edit, worked out: the next edit begins
// from them. Good for as many of a recipe's steps as begin it alike, whichever scene's it is.
struct RecipeKept {
    std::shared_ptr<const world::GroundRecipe> recipe;
    RecipeMapFiles maps;
    std::vector<world::RecipeChannels::Channel> channels;
};
struct RecipeFiles {
    std::unordered_map<u64, RecipeMapFiles> scenes;
    RecipeKept kept;
};

std::shared_ptr<const world::HeightMap> read_recipe_map(const std::string& name, std::string& error) {
    const std::filesystem::path path(std::u8string(name.begin(), name.end()));
    auto map = std::make_shared<world::HeightMap>();
    if (auto bad = read_height_map_file(path, *map)) {
        error = *bad;
        return nullptr;
    }
    return map;
}

bool takes_map(const world::RecipeStep& s) {
    return s.kind == world::RecipeStepKind::import || s.kind == world::RecipeStepKind::stamp;
}

bool same_map(const world::HeightMap* a, const world::HeightMap* b) {
    if (a == b) return true;
    if (a == nullptr || b == nullptr) return false;
    return a->width == b->width && a->height == b->height && a->values == b->values;
}

Json recipe_area_json(const world::RecipeArea& a) {
    if (a.everywhere) return "everywhere";
    if (a.nowhere()) return nullptr;
    return {{"from", Json::array({a.x0, a.z0})}, {"to", Json::array({a.x1, a.z1})}};
}

} // namespace

void register_terrain_commands(ai::CommandRegistry& registry, EditorState& state) {
    add(registry, state,
        {"create_terrain",
         "Makes ground: a height field tile for every 64 m cell the area [from, to] (x, z "
         "metres) touches, replacing tiles already there. Flat at `height`, or rolling `hills`. "
         "Tiles join their neighbours seamlessly; they draw at every distance, cast shadows "
         "and light the scene (GI) once their meshes are built (get_terrain: building). "
         "`samples` (per tile side: 8, 16, 32, 64 or 128, that is 8 m to 0.5 m apart; default "
         "64, 1 m) can only change while there is no terrain. At most 4096 tiles a command. "
         "Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"from", "to"}},
              {"properties",
               {{"from", point_schema("[x, z], metres: one corner of the area.")},
                {"to", point_schema("[x, z], metres: the opposite corner.")},
                {"height", number(-10000, 10000, "Flat ground's height, metres (without hills). Default 0.")},
                {"hills", hills_schema()},
                {"samples", {{"type", "integer"}, {"enum", {8, 16, 32, 64, 128}},
                             {"description", "Height samples per tile side."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Terrain& t = state.scene.terrain;
             std::string error;
             const std::optional<Area> area = area_of(args["from"], args["to"], error);
             if (!area) return CommandResult::failure(error);
             const u32 samples_before = t.samples();
             // In a streamed world whose files hold tiles, the spacing is theirs.
             // (0: the world has none, or none is open; a plain u32 keeps GCC's
             // maybe-uninitialized check quiet.)
             const u32 ground = state.world != nullptr && state.world->active(state.scene_generation)
                                    ? state.world->ground_samples().value_or(0u)
                                    : 0u;
             u32 samples = args.value("samples", ground != 0 ? ground : samples_before);
             if (ground != 0 && samples != ground) {
                 return CommandResult::failure("the open world's terrain tiles are " + std::to_string(ground) +
                                               " samples a side; its terrain cannot take another");
             }
             if (samples != samples_before && !t.empty()) {
                 return CommandResult::failure("samples is " + std::to_string(samples_before) +
                                               " and can change only while there is no terrain "
                                               "(remove_terrain with all first)");
             }
             std::optional<world::HillsSettings> hills;
             if (args.contains("hills")) {
                 const Json& h = args["hills"];
                 world::HillsSettings s;
                 s.base = h.value("base", s.base);
                 s.amplitude = h.value("amplitude", s.amplitude);
                 s.size = h.value("size", s.size);
                 s.octaves = h.value("octaves", s.octaves);
                 s.seed = h.value("seed", s.seed);
                 hills = s;
             }
             const float flat = args.value("height", 0.0f);
             const std::vector<CellCoord> cells = cells_in(*area);
             const usize n = samples;
             usize added = 0;
             for (const CellCoord c : cells) added += t.find(c) == nullptr ? usize{1} : usize{0};
             if (cells.size() * n * n > k_max_samples_per_command) {
                 return CommandResult::failure(
                     "the area needs " + std::to_string(cells.size() * n * n) + " heights; at most " +
                     std::to_string(k_max_samples_per_command) + " a command (" +
                     std::to_string(k_max_samples_per_command / (n * n)) + " tiles of " + std::to_string(n) +
                     " samples): split it");
             }
             if ((t.size() + added) * n * n > k_max_terrain_samples) {
                 return CommandResult::failure("the terrain would hold " + std::to_string(t.size() + added) +
                                               " tiles; at most " + std::to_string(k_max_terrain_samples / (n * n)) +
                                               " of " + std::to_string(n) + " samples loaded at once");
             }
             if (auto over = ground_over_memory(state, t.size() + added, n)) return CommandResult::failure(*over);
             if (auto refused = ground_not_loaded(state, cells)) return CommandResult::failure(*refused);
             auto before = keep(state, snapshot(t, cells, edit_jobs(state)));
             t.set_samples(samples);
             const double spacing = t.spacing();
             // Made in parallel (on the terrain's workers and this thread), set in order.
             std::vector<Terrain::Heights> made(cells.size());
             const auto make = [&](usize begin, usize end) {
                 for (usize k = begin; k < end; ++k) {
                     const CellCoord c = cells[k];
                     Terrain::Heights& heights = made[k];
                     if (!hills) {
                         heights.assign(n * n, flat);
                         continue;
                     }
                     heights.resize(n * n);
                     for (usize j = 0; j < n; ++j) {
                         const double z = c.z * world::k_cell_size + static_cast<double>(j) * spacing;
                         world::hills_row(*hills, c.x * world::k_cell_size, spacing, z, {heights.data() + j * n, n});
                     }
                 }
             };
             for_tiles(edit_jobs(state), cells.size(), make);
             // (Hills are clamped and `height` is within the schema's range: not checked again.)
             for (usize k = 0; k < cells.size(); ++k) t.set_valid(cells[k], std::move(made[k]));
             auto after = keep(state, snapshot(t, cells, edit_jobs(state)));
             record(state, context, std::move(before), std::move(after), samples_before, t.samples());
             Json out = {{"tiles", cells.size()},
                         {"first_cell", cell_json(area->first)},
                         {"last_cell", cell_json(area->last)},
                         {"samples", t.samples()},
                         {"spacing", t.spacing()},
                         {"terrain_tiles", t.size()}};
             out["heights"] = height_range(t, cells, edit_jobs(state));
             return CommandResult::success(std::move(out));
         }});

    add(registry, state,
        {"remove_terrain",
         "Removes the terrain tiles of every 64 m cell the area [from, to] (x, z metres) "
         "touches, or every tile with all (in a streamed world: every tile loaded). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"from", point_schema("[x, z], metres: one corner of the area.")},
                {"to", point_schema("[x, z], metres: the opposite corner.")},
                {"all", {{"type", "boolean"}, {"description", "Every tile (from and to are not needed)."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Terrain& t = state.scene.terrain;
             std::vector<CellCoord> cells;
             if (args.value("all", false)) {
                 for (const auto& [c, h] : t.tiles()) cells.push_back(c);
             } else if (args.contains("from") && args.contains("to")) {
                 std::string error;
                 const std::optional<Area> area = area_of(args["from"], args["to"], error);
                 if (!area) return CommandResult::failure(error);
                 const std::vector<CellCoord> touched = cells_in(*area);
                 // Ground on disk there would stream back: refused, as for the other commands.
                 if (auto refused = ground_not_loaded(state, touched)) return CommandResult::failure(*refused);
                 for (const CellCoord c : touched) {
                     if (t.find(c) != nullptr) cells.push_back(c);
                 }
             } else {
                 return CommandResult::failure("give from and to, or all");
             }
             if (auto refused = ground_not_loaded(state, cells)) return CommandResult::failure(*refused);
             // What the tiles held is moved into the undo step, back into the terrain when the
             // step is undone and into the step again when it is redone: no copy made and
             // nothing freed, however many tiles (4,096 are 200 MB).
             const std::shared_ptr<TileStates> held = keep(state, take_tiles(t, cells));
             const auto out = std::make_shared<bool>(false); // the terrain has them (undone)
             context.record(ground_change(
                 state, nullptr, false,
                 [&state, held, out, samples = t.samples()] {
                     Terrain& ground = state.scene.terrain;
                     if (ground.empty()) ground.set_samples(samples);
                     const usize n = ground.samples();
                     bool fits = !*out;
                     for (const TileState& s : *held) {
                         fits = fits && s.heights && s.heights->size() == n * n && ground.find(s.cell) == nullptr &&
                                (s.paint.empty() || s.paint.size() == n * n * world::k_paint_channels);
                     }
                     if (!fits) {
                         // (Another spacing since, or ground there: as any step puts tiles back, by copies.)
                         if (!*out) put_back(ground, *held, edit_jobs(state));
                         return;
                     }
                     for (TileState& s : *held) {
                         ground.restore(s.cell, std::move(*s.heights), s.version);
                         s.heights.reset();
                         if (!s.paint.empty()) ground.restore_paint(s.cell, std::move(s.paint), s.paint_version);
                         s.paint = {};
                     }
                     *out = true;
                 },
                 [&state, held, out] {
                     Terrain& ground = state.scene.terrain;
                     if (*out) {
                         std::vector<CellCoord> again;
                         again.reserve(held->size());
                         for (const TileState& s : *held) again.push_back(s.cell);
                         *held = take_tiles(ground, again);
                         // A tile gone meanwhile (streamed out: its ground is on disk) is no longer
                         // this step's to put back: undo leaves whatever is there then.
                         std::erase_if(*held, [](const TileState& s) { return !s.heights.has_value(); });
                         *out = false;
                     } else {
                         // (After a put back by copies: the ground's own blocks go, freed a share a frame.)
                         FreeInShares& trash = *state.ground_trash;
                         for (const TileState& s : *held) {
                             Terrain::Paint paint = ground.take_paint(s.cell);
                             std::optional<Terrain::Heights> heights = ground.remove(s.cell);
                             if (trash.waiting() >= FreeInShares::k_most) continue;
                             if (paint.capacity() != 0) trash.paint.push_back(std::move(paint));
                             if (heights) trash.heights.push_back(std::move(*heights));
                         }
                     }
                 }));
             return CommandResult::success({{"removed", cells.size()}, {"terrain_tiles", t.size()}});
         }});

    add(registry, state,
        {"set_terrain_heights",
         "Sets one tile's heights (adding the tile if the cell has none): samples x samples "
         "numbers (get_terrain gives samples), row by row from the cell's corner (lowest x and "
         "z) along +x, rows along +z; sample (i, j) is at the corner plus (i, j) times the "
         "spacing. Metres, -10000 to 10000. For hand-made or imported ground. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"cell", "heights"}},
              {"properties",
               {{"cell", {{"type", "array"},
                          {"items", {{"type", "integer"}, {"minimum", -2147483648.0}, {"maximum", 2147483647.0}}},
                          {"minItems", 2},
                          {"maxItems", 2},
                          {"description", "[x, z]: the cell (64 m; cell [0, 0] spans 0 to 64 m on x and z)."}}},
                {"heights", {{"type", "array"},
                             {"items", {{"type", "number"}, {"minimum", -10000}, {"maximum", 10000}}},
                             {"minItems", 64},
                             {"maxItems", 16384}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Terrain& t = state.scene.terrain;
             const CellCoord cell{args["cell"][0].get<i32>(), args["cell"][1].get<i32>()};
             const Json& values = args["heights"];
             const usize n = t.samples();
             if (values.size() != n * n) {
                 return CommandResult::failure("heights must hold " + std::to_string(n * n) + " numbers (" +
                                               std::to_string(n) + " samples a side), not " +
                                               std::to_string(values.size()));
             }
             if (t.find(cell) == nullptr && (t.size() + 1) * n * n > k_max_terrain_samples) {
                 return CommandResult::failure("the terrain holds the most tiles it may (" + std::to_string(t.size()) +
                                               ") until terrain streams");
             }
             if (t.find(cell) == nullptr) {
                 if (auto over = ground_over_memory(state, t.size() + 1, n)) return CommandResult::failure(*over);
             }
             Terrain::Heights heights(n * n);
             for (usize i = 0; i < n * n; ++i) heights[i] = values[i].get<float>();
             const std::vector<CellCoord> cells{cell};
             if (auto refused = ground_not_loaded(state, cells)) return CommandResult::failure(*refused);
             auto before = keep(state, snapshot(t, cells, edit_jobs(state)));
             t.set(cell, std::move(heights));
             auto after = keep(state, snapshot(t, cells, edit_jobs(state)));
             record(state, context, std::move(before), std::move(after), t.samples(), t.samples());
             Json out = {{"cell", cell_json(cell)}, {"terrain_tiles", t.size()}};
             out["heights"] = height_range(t, cells, edit_jobs(state));
             return CommandResult::success(std::move(out));
         }});

    add(registry, state,
        {"sculpt_terrain",
         "Sculpts the ground with a round brush along a stroke (one point is one dab): raise or "
         "lower (strength in metres at the centre), smooth (towards the average of each sample's "
         "neighbours) or flatten (towards `height`; strength 0 to 1 is how far a dab goes); hole "
         "takes the ground away where the brush is at least half (a cave's or a dungeon's mouth: "
         "walked into from the open world with no loading, the cave a placed mesh below; drawing, "
         "collision, shadows, light and plants all leave it out), and fill gives a hole ground "
         "again, level with the mean of the ground round it (none near: `height`). Other ops leave "
         "a hole as it is. The "
         "brush fades out over the outer `falloff` part of its radius, and dabs are made at least "
         "every quarter radius along the stroke. Only existing tiles change (create_terrain makes "
         "ground; ground of an open world not loaded yet is left as it is: cells_not_loaded). At "
         "most 4096 cells, 65536 dabs and 16.7 million heights reached (dabs x square) a call. The editor's brush tool sends one call a frame while dragging, as one undo step. "
         "Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"op", "points"}},
              {"properties",
               {{"op", {{"type", "string"}, {"enum", {"raise", "lower", "smooth", "flatten", "hole", "fill"}}}},
                {"points", {{"type", "array"}, {"items", point_schema("[x, z], metres.")}, {"minItems", 1},
                            {"maxItems", k_max_points}}},
                {"radius", number(0.5, 2000, "Metres. Default 8.")},
                {"strength", number(0, 1000, "raise/lower: metres a dab at the centre (default 1); smooth/flatten: "
                                             "0 to 1 (default 0.5).")},
                {"falloff", number(0, 1, "The outer part of the radius over which it fades. Default 0.5.")},
                {"height", number(-10000, 10000, "flatten: the height to flatten to; fill: the height where the dab "
                                                 "reaches no ground. Default 0.")},
                {"continues", {{"type", "boolean"},
                               {"description", "The first point is the last call's last dab (a drag going on): "
                                               "not dabbed again. Default false."}}}}}},
         false,
         [&state, current = std::make_shared<std::shared_ptr<SculptStroke>>()](const Json& args,
                                                                            CommandContext& context) {
             std::shared_ptr<SculptStroke>& stroke = *current; // the newest step's
             Terrain& t = state.scene.terrain;
             world::Brush brush;
             brush.op = brush_op(args["op"].get<std::string>());
             brush.radius = args.value("radius", 8.0);
             const bool metres = brush.op == world::BrushOp::raise || brush.op == world::BrushOp::lower;
             brush.strength = args.value("strength", metres ? 1.0f : 0.5f);
             if (!metres) brush.strength = std::min(brush.strength, 1.0f);
             brush.falloff = args.value("falloff", 0.5f);
             brush.height = args.value("height", 0.0f);
             std::vector<world::GroundPoint> points;
             for (const Json& p : args["points"]) points.push_back({p[0].get<double>(), p[1].get<double>()});
             std::vector<world::GroundPoint> dabs = world::brush_dabs(brush, points, k_max_stroke_dabs);
             if (dabs.size() > k_max_stroke_dabs) {
                 return CommandResult::failure("the stroke makes over " + std::to_string(k_max_stroke_dabs) +
                                               " dabs (one every quarter radius): a shorter stroke a call");
             }
             if (args.value("continues", false) && dabs.size() > 1) dabs.erase(dabs.begin());
             const double side = 2.0 * brush.radius / t.spacing() + 1.0;
             if (static_cast<double>(dabs.size()) * side * side > k_max_stroke_samples) {
                 return CommandResult::failure("the stroke's dabs reach over " +
                                               std::to_string(k_max_samples_per_command) +
                                               " heights in all: a smaller radius or fewer points a call");
             }
             return stroke_step(state, context, stroke, brush, dabs,
                                [&state, &t, &brush](const world::GroundPoint& d, std::vector<CellCoord>& changed) {
                                    world::apply_brush(t, brush, d.x, d.z, changed, edit_jobs(state));
                                },
                                true);
         }});

    add(registry, state,
        {"paint_terrain",
         "Paints a terrain layer (set_terrain_layers; 1 for the second, up to 7) onto the ground "
         "with a round brush along a stroke (one point is one dab): `paint` raises the layer's "
         "painted weight there, `erase` lowers it; strength (0 to 1) is how far a dab goes "
         "towards full (or none) at the centre, fading over the outer `falloff` part of the "
         "radius. A painted layer covers the layers before it as its own slope and height bands "
         "do (the larger of the two counts); the first layer lies under all and is not painted. "
         "Weights are kept per height sample (get_terrain's spacing) and saved with the tile. Only "
         "existing tiles; the same limits and drag merging as sculpt_terrain. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"layer", "points"}},
              {"properties",
               {{"op", {{"type", "string"}, {"enum", {"paint", "erase"}}, {"description", "Default paint."}}},
                {"layer", {{"type", "integer"}, {"minimum", 1}, {"maximum", world::k_paintable_layers},
                           {"description", "The layer's place in set_terrain_layers' list (0: the first)."}}},
                {"points", {{"type", "array"}, {"items", point_schema("[x, z], metres.")}, {"minItems", 1},
                            {"maxItems", k_max_points}}},
                {"radius", number(0.5, 2000, "Metres. Default 8.")},
                {"strength", number(0, 1, "How far a dab goes at the centre. Default 0.5.")},
                {"falloff", number(0, 1, "The outer part of the radius over which it fades. Default 0.5.")},
                {"continues", {{"type", "boolean"},
                               {"description", "The first point is the last call's last dab (a drag going on): "
                                               "not dabbed again. Default false."}}}}}},
         false,
         [&state, current = std::make_shared<std::shared_ptr<SculptStroke>>()](const Json& args,
                                                                            CommandContext& context) {
             Terrain& t = state.scene.terrain;
             world::Brush brush;
             brush.radius = args.value("radius", 8.0);
             brush.strength = args.value("strength", 0.5f);
             brush.falloff = args.value("falloff", 0.5f);
             const u32 layer = args["layer"].get<u32>();
             const bool erase = args.value("op", std::string("paint")) == "erase";
             std::vector<world::GroundPoint> points;
             for (const Json& p : args["points"]) points.push_back({p[0].get<double>(), p[1].get<double>()});
             std::vector<world::GroundPoint> dabs = world::brush_dabs(brush, points, k_max_stroke_dabs);
             if (dabs.size() > k_max_stroke_dabs) {
                 return CommandResult::failure("the stroke makes over " + std::to_string(k_max_stroke_dabs) +
                                               " dabs (one every quarter radius): a shorter stroke a call");
             }
             if (args.value("continues", false) && dabs.size() > 1) dabs.erase(dabs.begin());
             const double side = 2.0 * brush.radius / t.spacing() + 1.0;
             if (static_cast<double>(dabs.size()) * side * side > k_max_stroke_samples) {
                 return CommandResult::failure("the stroke's dabs reach over " +
                                               std::to_string(k_max_samples_per_command) +
                                               " samples in all: a smaller radius or fewer points a call");
             }
             CommandResult result = stroke_step(
                 state, context, *current, brush, dabs,
                 [&state, &t, &brush, layer, erase](const world::GroundPoint& d, std::vector<CellCoord>& changed) {
                     world::apply_paint(t, brush, layer, erase, d.x, d.z, changed, edit_jobs(state));
                 },
                 false, erase);
             if (result.ok && layer >= t.material.layers.size()) {
                 result.value["warning"] = "there is no layer " + std::to_string(layer) +
                                           " yet (set_terrain_layers): its paint shows once there is";
             }
             return result;
         }});

    add(registry, state,
        {"import_height_map",
         "Makes ground from a height map file over the area [from, to] (x, z metres; the image's "
         "first row at `from`'s z, its first column at `from`'s x): a tile for every 64 m cell the "
         "area touches (replacing tiles there; samples outside the area keep their height, or the "
         "image's edge on new tiles), black at `low` and white at `high` metres. Files: .r16 or "
         ".raw (16-bit little-endian, square: World Machine, Gaea), .pgm (8 or 16 bit) and .png (8 or "
         "16 bit; a colour image's grey), relative "
         "to the editor's working folder. The terrain's spacing; at most 4096 tiles. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"file", "from", "to"}},
              {"properties",
               {{"file", {{"type", "string"}, {"minLength", 1}, {"maxLength", 1024}}},
                {"from", point_schema("[x, z], metres: where the image's first sample goes.")},
                {"to", point_schema("[x, z], metres: where its last goes.")},
                {"low", number(-10000, 10000, "Metres for black. Default 0.")},
                {"high", number(-10000, 10000, "Metres for white. Default 100.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             Terrain& t = state.scene.terrain;
             const std::string name = args["file"].get<std::string>();
             const std::filesystem::path path(std::u8string(name.begin(), name.end()));
             std::string error;
             // (Where the time goes, in the result: a big map is most of a second.)
             using Clock = std::chrono::steady_clock;
             Clock::time_point since = Clock::now();
             const auto lap = [&since] {
                 const Clock::time_point now = Clock::now();
                 const double ms = std::chrono::duration<double, std::milli>(now - since).count();
                 since = now;
                 return std::round(ms * 10.0) / 10.0;
             };
             // A RAW map is read off its file's bytes where they lie (no copy as floats: an 8k
             // map's is 268 MB and a third of a second); the others as a HeightMap.
             world::HeightMap map;
             world::RawHeightMap raw;
             std::optional<FileBytes> file;
             if (raw_extension(path)) {
                 file = read_file_bytes(path, error);
                 if (!file) return CommandResult::failure(error);
                 if (auto bad = world::raw_height_map(file->span(), raw)) {
                     return CommandResult::failure(path_to_utf8(path) + ": " + *bad);
                 }
             } else if (auto bad = read_height_map_file(path, map, edit_jobs(state))) {
                 return CommandResult::failure(*bad);
             }
             const double read_ms = lap();
             const u32 map_width = raw.side != 0 ? raw.side : map.width;
             const u32 map_height = raw.side != 0 ? raw.side : map.height;
             const std::optional<Area> area = area_of(args["from"], args["to"], error);
             if (!area) return CommandResult::failure(error);
             const double fx = args["from"][0].get<double>(), fz = args["from"][1].get<double>();
             const double tx = args["to"][0].get<double>(), tz = args["to"][1].get<double>();
             if (fx == tx || fz == tz) return CommandResult::failure("from and to must differ on x and on z");
             const float low = args.value("low", 0.0f);
             const float high = args.value("high", 100.0f);
             std::vector<CellCoord> cells = cells_in(*area);
             {
                 // A `to` on a cell's edge puts the image's last row or column
                 // on the next cell's first samples: a tile there takes them
                 // (no step at the edge); none, and no tile is made for them.
                 const CellCoord end = world::cell_of({std::max(fx, tx), 0.0, std::max(fz, tz)});
                 for (i32 z = area->first.z; z <= end.z; ++z) {
                     for (i32 x = area->first.x; x <= end.x; ++x) {
                         if ((x > area->last.x || z > area->last.z) && t.find({x, z}) != nullptr) {
                             cells.push_back({x, z});
                         }
                     }
                 }
             }
             const usize n = t.samples();
             usize added = 0;
             for (const CellCoord c : cells) added += t.find(c) == nullptr ? usize{1} : usize{0};
             // (The tiles past a `to` on a cell's edge take only their first row or column: the
             // area's own cells are what the limit counts, so a 4 km map over 4 km is taken.)
             if (area->count() * n * n > k_max_samples_per_command) {
                 return CommandResult::failure("the area needs " + std::to_string(area->count() * n * n) +
                                               " heights; at most " + std::to_string(k_max_samples_per_command) +
                                               " a command: split it");
             }
             if ((t.size() + added) * n * n > k_max_terrain_samples) {
                 return CommandResult::failure("the terrain would hold " + std::to_string(t.size() + added) +
                                               " tiles; at most " + std::to_string(k_max_terrain_samples / (n * n)));
             }
             if (auto over = ground_over_memory(state, t.size() + added, n)) return CommandResult::failure(*over);
             if (auto refused = ground_not_loaded(state, cells)) return CommandResult::failure(*refused);
             auto before = keep(state, snapshot(t, cells, edit_jobs(state)));
             const double before_ms = lap();
             const double spacing = t.spacing();
             const double x0 = std::min(fx, tx), x1 = std::max(fx, tx);
             const double z0 = std::min(fz, tz), z1 = std::max(fz, tz);
             // Read off the map in parallel (on the terrain's workers and this thread), set in order.
             std::vector<Terrain::Heights> made(cells.size());
             for_tiles(edit_jobs(state), cells.size(), [&](usize begin, usize end) {
                 for (usize k = begin; k < end; ++k) {
                     const CellCoord c = cells[k];
                     const Terrain::Heights* old = std::as_const(t).find(c);
                     Terrain::Heights& heights = made[k];
                     heights.resize(n * n);
                     for (usize j = 0; j < n; ++j) {
                         for (usize i = 0; i < n; ++i) {
                             const double x = c.x * world::k_cell_size + static_cast<double>(i) * spacing;
                             const double z = c.z * world::k_cell_size + static_cast<double>(j) * spacing;
                             const bool inside = x >= x0 && x <= x1 && z >= z0 && z <= z1;
                             if (!inside && old != nullptr) {
                                 heights[j * n + i] = (*old)[j * n + i];
                                 continue;
                             }
                             const double u = (x - fx) / (tx - fx), w = (z - fz) / (tz - fz);
                             const float v = raw.side != 0 ? raw.at(u, w) : map.at(u, w);
                             heights[j * n + i] = std::clamp(low + (high - low) * v, -world::k_max_terrain_height,
                                                             world::k_max_terrain_height);
                         }
                     }
                 }
             });
             const double heights_ms = lap();
             // (Each height is clamped above: within what a tile may hold.)
             for (usize k = 0; k < cells.size(); ++k) t.set_valid(cells[k], std::move(made[k]));
             record_from(state, context, std::move(before), t.samples(), t.samples());
             const double set_ms = lap();
             Json out = {{"tiles", cells.size()},
                         {"width", map_width},
                         {"height", map_height},
                         {"first_cell", cell_json(area->first)},
                         {"last_cell", cell_json(area->last)}};
             out["heights"] = height_range(t, cells, edit_jobs(state));
             out["ms"] = {{"read", read_ms}, {"before", before_ms}, {"heights", heights_ms}, {"set", set_ms}, {"range", lap()}};
             return CommandResult::success(std::move(out));
         }});

    add(registry, state,
        {"get_ground_recipe",
         "The ground recipe (set_ground_recipe): its steps in order, and where each can change the "
         "ground (`areas`: \"everywhere\", a rectangle [from, to] in metres, or null for a step turned off).",
         Json{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}},
         true,
         [&state](const Json&, CommandContext&) {
             const world::GroundRecipe& recipe = state.scene.recipe;
             Json areas = Json::array();
             for (const world::RecipeStep& s : recipe.steps) areas.push_back(recipe_area_json(world::recipe_step_area(s)));
             // (Each path by the name the road commands know it by.)
             Json steps = Json::parse(world::save_ground_recipe(recipe));
             const std::vector<std::string> names = path_names(recipe);
             for (usize i = 0; i < names.size() && i < steps.size(); ++i) {
                 if (!names[i].empty()) steps[i]["name"] = names[i];
             }
             return CommandResult::success({{"steps", std::move(steps)}, {"areas", std::move(areas)}});
         }});

    add(registry, state,
        {"set_ground_recipe",
         "Sets the ground recipe: the ordered steps that make the ground from height maps and rules, "
         "none of which changes a file. Give the whole list each time (get_ground_recipe reads it); "
         "the ground follows only where the list, or a map's file, differs from before, and by the "
         "difference: what was sculpted by hand on top stays. Each step: `kind` (import: a height map "
         "laid over [from, to], replacing what the steps before left; stamp: the same, added; noise; "
         "terrace; raise; flatten), and optionally `name`, `enabled`, `strength` 0 to 1, `outline` "
         "(3 or more [x, z] points: the step lies inside them) and `falloff` (metres over which it "
         "fades in from its edge). import and stamp take `file` (.r16, .raw, .pgm, .png), `from`, `to`, "
         "`low`, `high` (and are given back with `made_with`, the editor's mark of the map the ground "
         "was made with: leave it as read); noise takes `amount` (metres either side), `wavelength`, `octaves`, `seed`, "
         "`ridged`; terrace takes `amount` (metres a step) and `sharpness` 0 to 1; raise takes "
         "`amount`; flatten takes `height`; river and path take `path` (2 or more {x, z, width} points along a "
         "spline, upstream first for a river; no outline) and `amount` (river: metres of water over its bed, "
         "default 1; path: its steepest grade, rise over run, 0.01 to 1), and read the ground the steps before "
         "them leave along it: a river's water never runs uphill (it cuts through rises and pools in dips), "
         "each stretch classed by its fall (pool-riffle, plane-bed, step-pool, cascade, falls) and its bed carved "
         "to match, low banks built up to keep its water in where it runs (where it pools, the ground is only cut); a path is flat across, cut into rises and built over dips; "
         "a path also takes `surface` plain (default), trail or road (a trail or road at most 64 m wide), `layer` 0 to 7 (the "
         "terrain layer painted over a trail or road, fading over `edge` metres past its sides, 0 to 16, default 0.75; "
         "drawn, not stored in the terrain's paint) and `dip` (a trail: metres worn down in its middle, 0 to 2, "
         "default 0.12) and `wear` (0 new, default, to 1: a road's cracks, patches and potholes, a trail's ruts and "
         "mud holes, scattered along it as decals, the same each time; stomps clear those in their bowl) and `wear_pictures` (at most 16 "
         "picture decals scattered with the wear, each {maps (as a material's: its colour image's alpha is its outline), "
         "height_map (an image whose dark parts sink into the surface) with height_surface (the image's level that is the "
         "surface, 0.01 to 1, default 0.5) and depth (metres its darkest sinks, 0 to 2), size (metres, 0.1 to 8, default 1.5), "
         "aspect (width over length, 0.1 to 10), spread (how much smaller some are, 0 to 0.9), every (metres of path a "
         "picture at wear 1, 1 to 1000, default 20), turn (0 along the path to 1 any way round), color, roughness, opacity}; "
         "all wear fades out by 256 m from the camera) and `baked` (bake_path's "
         "frozen stretches: give them back as get_ground_recipe reads them, or `baked_from`, the index of the step "
         "now whose stretches it keeps) and `props` (roadside props that place themselves; dress_road puts a ready-made set "
         "on): up to 16 rules {kit (a kit's name), placing: spaced (one every `spacing` metres), bends (along the outside of "
         "each bend too tight for `speed` km/h, `lead` metres before and after), drops (where the ground falls `drop` metres "
         "within `drop_reach` past the edge) or guards (both), side: left, right, both, alternate or outside, `offset` "
         "metres past the edge, `turn` radians from facing the way its side's traffic runs, `start`, `jitter` 0 to 0.45, "
         "`seed`, `wires` true with `wire_height`, `wire_sag`, `wire_count` 1 to 6 across `wire_spread` metres}, and "
         "`prop_changes` (props changed by hand, change_road_prop's: give them back as read); a road also lays a mesh along it (4 cm over the ground, walls down its sides), its look "
         "in `road`: {color (linear 0 to 1, default dark asphalt), roughness (default 0.75), tiling (metres a "
         "texture repeat, default 4), maps (as a material's), soft_edge (0 a hard edge to 1, default 1: its outermost strip "
         "frays into the ground's own layers; not where its edge lies on another road, so roads join), puddles (how much rain "
         "gathers in its wheel tracks and along its sides, 0 to 2, default 1), snow_tracks (how packed the snow is where "
         "wheels run, 0 to 1, default 1), dry_roughness (what its roughness image comes to on a dry road, as a mean, its "
         "detail kept: left out, automatic: an image that reads as wet or polished, a mean under 0.5, is brought to 0.8, "
         "any other left as it is; 0: as the image has it; else the mean, to 1; rain, ice and snow still wet it), "
         "image (what its colour image is of: auto, tile, whole or half: a road pack's picture of the road itself, its verges and "
         "painted lines in it, is fitted from edge to edge, half a road mirrored; auto: one whose alpha fades out along one side "
         "or two opposite ones), image_way (which way the road runs in it: auto, up or right), image_flipped (true: the other way round across the road, for half a road whose "
         "verge came out in its middle), image_length (metres of road it "
         "covers; 0, the default: unstretched), clear_crossings (default true: its lines and verges stop where roads cross)}; scatter layers keep off trails, roads and the poles and wires along them (keep_off_paths); "
         "both fade out over `falloff` past their edge, and a change under any of a river's or path's length "
         "moves all of it. A river carries water unless `water` is false: river bodies at its levels and a lake "
         "over each pool, marked from_recipe and made again whenever the recipe changes (`water` in the result "
         "names them). erode takes an `outline` (at most 512 m across each way), `amount` (rain: drops a square "
         "metre, 0.05 to 4, default 1) and `seed`, and reads the ground the steps before leave in it: drops run "
         "downhill, cutting gullies where they speed up and laying soil down where they slow; a change under "
         "any of it moves all of it. An import step makes tiles where its rectangle has none; "
         "every other step shapes the tiles there are. In an open world, ground the changed steps "
         "reach that is not loaded is brought in first: the command then fails with \"loading "
         "ground\", and the same steps given again once get_world shows it loaded are taken (at "
         "most 4096 cells of ground a command at 64 samples a tile; 1024 at 128). Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"steps"}},
              {"properties",
               {{"steps",
                 {{"type", "array"},
                  {"maxItems", world::k_max_recipe_steps},
                  {"items", {{"type", "object"}}},
                  {"description", "The steps, first to last. [] for no recipe (the ground stays as it is "
                                  "but for what the steps had added). {same_as: k} alone stands for step k of the recipe now, "
                                  "unchanged."}}}}}},
         false,
         [&state, files = std::make_shared<RecipeFiles>()](const Json& args, CommandContext& context) {
             // Ground asked for by an earlier call is let go unless this one asks again ("loading
             // ground"): whatever else it ends in, the ask is over.
             bool asking = false;
             struct LetGo {
                 EditorState& state;
                 const bool& asking;
                 ~LetGo() {
                     if (!asking && state.world != nullptr && state.world->active(state.scene_generation)) state.world->bring({});
                 }
             } let_go{state, asking};
             Terrain& t = state.scene.terrain;
             world::GroundRecipe recipe;
             // A step may name the step whose baked stretches it keeps (`baked_from`: its index in
             // the recipe as it is) instead of giving them as text: the panel's edits, so a long
             // baked road is not written and read again each tick.
             Json steps = args["steps"];
             std::vector<std::pair<usize, usize>> baked_from; // (new step, old step)
             std::vector<std::pair<usize, usize>> same_as; // (the same)
             if (steps.is_array()) {
                 for (usize i = 0; i < steps.size(); ++i) {
                     Json& step = steps[i];
                     // `same_as`: a step of the recipe now, all of it: neither written nor read as text, so
                     // one road of hundreds is changed at one road's cost.
                     if (step.is_object() && step.contains("same_as")) {
                         const Json& from = step["same_as"];
                         if (step.size() != 1 || !from.is_number_unsigned() || from.get<u64>() >= state.scene.recipe.steps.size()) {
                             return CommandResult::failure("steps[" + std::to_string(i) +
                                                           "].same_as must be the index of a step of the recipe now, and the step's only setting");
                         }
                         same_as.emplace_back(i, static_cast<usize>(from.get<u64>()));
                         step = {{"kind", "raise"}, {"amount", 0.0}}; // (stands in for it while the rest is read)
                         continue;
                     }
                     if (!step.is_object() || !step.contains("baked_from")) continue;
                     const Json& from = step["baked_from"];
                     if (!from.is_number_unsigned() || from.get<u64>() >= state.scene.recipe.steps.size() || step.contains("baked")) {
                         return CommandResult::failure("steps[" + std::to_string(i) +
                                                       "].baked_from must be the index of a step of the recipe now, given with no baked");
                     }
                     baked_from.emplace_back(i, static_cast<usize>(from.get<u64>()));
                     step.erase("baked_from");
                 }
             }
             if (const auto bad = world::load_ground_recipe(steps.dump(), recipe)) {
                 return CommandResult::failure(bad->message);
             }
             if (!same_as.empty()) {
                 // (Called what they are called now: a road given no name would be another "Road 1" once one before it goes.)
                 const std::vector<std::string> names = path_names(state.scene.recipe);
                 for (const auto& [i, k] : same_as) {
                     recipe.steps[i] = state.scene.recipe.steps[k];
                     if (!names[k].empty()) recipe.steps[i].name = names[k];
                 }
             }
             for (const auto& [i, k] : baked_from) {
                 const world::RecipeStep& was = state.scene.recipe.steps[k];
                 if (recipe.steps[i].kind != world::RecipeStepKind::path || was.kind != world::RecipeStepKind::path) {
                     return CommandResult::failure("steps[" + std::to_string(i) + "].baked_from: both must be path steps");
                 }
                 recipe.steps[i].baked = was.baked; // (shared, not copied)
             }
             const u64 generation = state.scene_generation;
             // (Looked up, not made: a command refused remembers nothing.)
             const RecipeMapFiles* const kept_maps =
                 files->scenes.contains(generation) ? &files->scenes.at(generation) : nullptr;
             const world::GroundRecipe& old = state.scene.recipe;
             // The maps as they are now, each file read once; a step turned off needs none.
             using Maps = RecipeMapFiles;
             Maps now;
             std::vector<const world::HeightMap*> new_maps(recipe.steps.size(), nullptr);
             for (usize i = 0; i < recipe.steps.size(); ++i) {
                 world::RecipeStep& s = recipe.steps[i];
                 s.made_with = 0; // (the editor's to say, whatever was sent; a step turned off has made no ground)
                 if (!takes_map(s) || !s.enabled) continue;
                 auto found = now.find(s.file);
                 if (found == now.end()) {
                     std::string error;
                     auto map = read_recipe_map(s.file, error);
                     if (map == nullptr) return CommandResult::failure("steps[" + std::to_string(i) + "]: " + error);
                     found = now.emplace(s.file, std::move(map)).first;
                 }
                 new_maps[i] = found->second.get();
                 recipe.steps[i].made_with = world::height_map_mark(*found->second);
             }
             // The maps the ground was made with: remembered, or (a scene just
             // opened) the file as it is now; a file gone since left its step out.
             Maps then;
             std::vector<std::string> unseen; // maps changed while the scene was closed
             std::vector<const world::HeightMap*> old_maps(old.steps.size(), nullptr);
             for (usize i = 0; i < old.steps.size(); ++i) {
                 const world::RecipeStep& s = old.steps[i];
                 if (!takes_map(s) || !s.enabled) continue;
                 auto found = then.find(s.file);
                 if (found == then.end()) {
                     std::shared_ptr<const world::HeightMap> map;
                     if (kept_maps != nullptr && kept_maps->contains(s.file)) {
                         map = kept_maps->at(s.file);
                     } else {
                         if (const auto read = now.find(s.file); read != now.end()) {
                             map = read->second;
                         } else {
                             std::string ignored;
                             map = read_recipe_map(s.file, ignored);
                         }
                         // (The map the ground was made with is gone: only its mark is left.)
                         if (s.made_with != 0 && (map == nullptr || world::height_map_mark(*map) != s.made_with)) {
                             unseen.push_back(s.file);
                         }
                     }
                     found = then.emplace(s.file, std::move(map)).first;
                 }
                 old_maps[i] = found->second.get();
             }
             // Which ground each step can change: a river's or path's is the cells along it.
             const world::RecipeChange change = world::recipe_change(old, recipe);
             const world::RecipeFootprints old_prints(old), new_prints(recipe, old_prints, change);
             // Their channels, worked out as they are asked for, those of the recipe as it is kept from edit to edit.
             world::RecipeChannels old_channels(old, old_maps, old_prints, k_max_recipe_work);
             world::RecipeChannels new_channels(recipe, new_maps, new_prints, k_max_recipe_work);
             if (files->kept.recipe != nullptr) {
                 const RecipeKept& kept = files->kept;
                 const std::vector<world::RecipeStep>& steps_kept = kept.recipe->steps;
                 for (usize i = 0; i < std::min(old.steps.size(), steps_kept.size()); ++i) {
                     const auto map = kept.maps.find(steps_kept[i].file);
                     // (A map gone since is another ground too.)
                     if (!world::recipe_steps_alike(old.steps[i], steps_kept[i]) ||
                         (takes_map(old.steps[i]) && old.steps[i].enabled &&
                          !same_map(old_maps[i], map == kept.maps.end() ? nullptr : map->second.get()))) {
                         break;
                     }
                     old_channels.give(i, kept.channels[i]);
                 }
             }
             // (Refused, or waiting for its ground: what was worked out of the recipe as it is is kept for the next try.)
             struct Keep {
                 RecipeKept& kept;
                 const world::GroundRecipe* recipe;
                 const RecipeMapFiles& maps;
                 const world::RecipeChannels& channels;
                 ~Keep() {
                     if (recipe != nullptr) kept = {std::make_shared<const world::GroundRecipe>(*recipe), maps, channels.known()};
                 }
             } keep_old{files->kept, &old, then, old_channels};
             const auto too_much = [&](usize heights) {
                 return CommandResult::failure(
                     "the change is " + std::to_string(heights) + " heights through steps; at most " +
                     std::to_string(k_max_recipe_work) + " a command: change fewer steps at once, or give "
                     "steps that lie everywhere an outline");
             };
             // Where the ground can differ: where the steps that differ lie, those whose file does, and the rivers,
             // paths and erode steps that read ground that moved, where they come out otherwise.
             std::vector<world::RecipeFootprint> touched;
             usize first = 0; // the steps before it are alike, maps and all
             {
                 const usize shared = std::min(old.steps.size(), recipe.steps.size());
                 while (first < shared && world::recipe_steps_alike(old.steps[first], recipe.steps[first]) &&
                        same_map(old_maps[first], new_maps[first])) {
                     ++first;
                 }
                 // The old step each new one was: counted from either end, and between them (as many in both) in order.
                 const usize old_between = old.steps.size() - change.first - change.last, between = recipe.steps.size() - change.first - change.last;
                 if (old_between != between) {
                     for (usize i = 0; i < old_between; ++i) touched.push_back(old_prints[change.first + i]);
                 }
                 const auto meets = [&touched](const world::RecipeFootprint& reads) {
                     return std::any_of(touched.begin(), touched.end(), [&](const world::RecipeFootprint& m) { return m.meets(reads); });
                 };
                 for (usize i = 0; i < recipe.steps.size(); ++i) {
                     const bool ends = recipe.steps.size() - i <= change.last;
                     if (i >= change.first && !ends && old_between != between) {
                         touched.push_back(new_prints[i]);
                         continue;
                     }
                     const usize k = ends && i >= change.first ? old.steps.size() - (recipe.steps.size() - i) : i;
                     if (i < first) {
                         new_channels.same_as(i, old_channels, k);
                         continue;
                     }
                     const world::RecipeStep &was = old.steps[k], &is = recipe.steps[i];
                     const bool alike = world::recipe_steps_alike(was, is) && same_map(old_maps[k], new_maps[i]);
                     const bool lined = is.kind == world::RecipeStepKind::river || is.kind == world::RecipeStepKind::path;
                     if (alike) {
                         // (A rule of the place and the height under it moves nothing itself; most of hundreds of roads
                         // are ruled out by their boxes.)
                         if ((!lined && is.kind != world::RecipeStepKind::erode) || !meets(world::recipe_reads_footprint(is, new_prints[i]))) {
                             new_channels.same_as(i, old_channels, k);
                             continue;
                         }
                     }
                     if (lined && world::recipe_same_shaping(was, is)) {
                         const world::RecipeChannel *a = old_channels.at(k), *b = new_channels.at(i);
                         if (a != nullptr && b != nullptr) {
                             world::RecipeFootprint moved = world::recipe_moved(was, *a, is, *b);
                             if (!moved.area.nowhere()) touched.push_back(std::move(moved));
                             continue;
                         }
                     }
                     if (old_channels.over() || new_channels.over()) break;
                     touched.push_back(old_prints[k]);
                     touched.push_back(new_prints[i]);
                 }
             }
             // (Each to its own limit, so whether a change is taken is not a matter of what was kept.)
             if (old_channels.over() || new_channels.over()) return too_much(std::max(old_channels.work(), new_channels.work()));
             world::RecipeArea area{false, 0.0, 0.0, -1.0, -1.0}; // the box of it all
             for (const world::RecipeFootprint& m : touched) area.add(m.area);
             const auto reached = [&touched, &area](CellCoord c, double spacing) {
                 return area.touches(c.x * world::k_cell_size, c.z * world::k_cell_size, (c.x + 1) * world::k_cell_size - spacing,
                                     (c.z + 1) * world::k_cell_size - spacing) &&
                        std::any_of(touched.begin(), touched.end(), [&](const world::RecipeFootprint& m) { return m.on(c, spacing); });
             };
             const bool streamed = state.world != nullptr && state.world->active(state.scene_generation);
             if (streamed && !area.nowhere()) {
                 // Ground in the world's files that is not loaded would be left as it was: every
                 // cell of ground the area reaches (its far edge too: a step's edge is its own,
                 // and on a cell's edge it is the next cell's first samples) must be in the
                 // scene. What is not is asked for (WorldStreaming::bring), and the caller
                 // gives the list again once it is in.
                 // A cell's samples lie from its corner to one spacing short of the next cell's.
                 // (The world's tiles: an undo may have put back tiles of another size for now.)
                 const usize side = state.world->ground_samples().value_or(t.samples());
                 const double spacing_here = world::k_cell_size / static_cast<double>(side);
                 std::vector<CellCoord> reach;
                 for (const CellCoord c : state.world->ground_cells()) {
                     if (reached(c, spacing_here)) reach.push_back(c);
                 }
                 std::sort(reach.begin(), reach.end(),
                           [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
                 // Bringing in more than the command could then change would be loaded for nothing.
                 const usize most = std::min(k_max_samples_per_command / (side * side),
                                             k_max_terrain_samples / (side * side));
                 if (reach.size() > most) {
                     return CommandResult::failure(
                         "the changed steps reach " + std::to_string(reach.size()) + " cells of the open world's ground; at most " +
                         std::to_string(most) + " a command: give steps that lie everywhere an outline, and change "
                         "the world a region at a time");
                 }
                 usize missing = 0, absent = 0;
                 for (const CellCoord c : reach) {
                     absent += t.find(c) == nullptr ? usize{1} : usize{0};
                     if (!state.world->ground_on_disk(c)) continue;
                     if (!state.world->ground_coming(c)) {
                         return CommandResult::failure("cell [" + std::to_string(c.x) + ", " + std::to_string(c.z) +
                                                       "] has ground in the open world that could not be read: "
                                                       "the steps reaching it cannot be changed");
                     }
                     ++missing;
                 }
                 if ((t.size() + absent) * side * side > k_max_terrain_samples) {
                     return CommandResult::failure("the ground the changed steps reach would make the terrain " +
                                                   std::to_string(t.size() + absent) + " tiles; at most " +
                                                   std::to_string(k_max_terrain_samples / (side * side)) +
                                                   ": move the camera nearer the change, or change less at once");
                 }
                 // The work the change will be (as k_max_recipe_work counts it, from the steps both
                 // lists start with alike): too much, and loading would be for nothing.
                 if (missing > 0) {
                     usize work = 0;
                     const auto count = [&](const world::RecipeFootprints& prints, usize from) {
                         for (usize k = from; k < prints.size(); ++k) {
                             for (const CellCoord c : reach) work += prints.on(k, c, spacing_here) ? side * side : usize{0};
                         }
                     };
                     count(new_prints, 0);
                     count(old_prints, change.first);
                     if (work > k_max_recipe_work) {
                         return CommandResult::failure(
                             "the change is " + std::to_string(work) + " heights through steps over the ground it "
                             "reaches; at most " + std::to_string(k_max_recipe_work) + " a command: change fewer steps "
                             "at once, or give steps that lie everywhere an outline");
                     }
                 }
                 if (missing > 0) {
                     state.world->bring(std::move(reach));
                     asking = true;
                     return CommandResult::failure(
                         "loading ground: " + std::to_string(missing) + " cells the changed steps reach are being "
                         "brought in (get_world shows loading); give the same steps again when they are loaded");
                 }
             }
             const usize n = t.samples();
             const double spacing = t.spacing();
             const double size = world::k_cell_size;
             std::vector<CellCoord> cells;
             if (!area.nowhere()) {
                 for (const auto& [cell, heights] : t.tiles()) {
                     if (reached(cell, spacing)) cells.push_back(cell);
                 }
             }
             usize added = 0;
             if (!area.nowhere()) {
                 std::unordered_set<CellCoord, world::CellCoordHash> made;
                 for (usize i = first; i < recipe.steps.size(); ++i) {
                     const world::RecipeStep& s = recipe.steps[i];
                     if (s.kind != world::RecipeStepKind::import || !s.enabled || !(s.strength > 0.0f)) continue;
                     const world::RecipeArea a = world::recipe_step_area(s);
                     if (a.everywhere || a.nowhere()) continue;
                     const Json from = Json::array({a.x0, a.z0}), to = Json::array({a.x1, a.z1});
                     std::string error;
                     const std::optional<Area> tiles = area_of(from, to, error);
                     if (!tiles) return CommandResult::failure("steps[" + std::to_string(i) + "]: " + error);
                     for (const CellCoord c : cells_in(*tiles)) {
                         if (t.find(c) != nullptr || !reached(c, spacing)) continue;
                         if (made.insert(c).second) cells.push_back(c);
                     }
                     if (made.size() > k_max_tiles_per_command) {
                         return CommandResult::failure("the import steps would make over " +
                                                       std::to_string(k_max_tiles_per_command) +
                                                       " tiles in one command: add them a few at a time");
                     }
                 }
                 added = made.size();
             }
             if (cells.size() * n * n > k_max_samples_per_command) {
                 return CommandResult::failure("the change reaches " + std::to_string(cells.size() * n * n) +
                                               " heights; at most " + std::to_string(k_max_samples_per_command) +
                                               " a command: change fewer steps at once, or give them outlines");
             }
             if ((t.size() + added) * n * n > k_max_terrain_samples) {
                 return CommandResult::failure("the terrain would hold " + std::to_string(t.size() + added) +
                                               " tiles; at most " + std::to_string(k_max_terrain_samples / (n * n)));
             }
             if (auto refused = ground_not_loaded(state, cells)) return CommandResult::failure(*refused);
             // Where each step lies, so a sample asks only the steps that reach it; and the work
             // in all (a height through a step), so one command is a bounded wait.
             std::vector<world::RecipeArea> old_areas, new_areas;
             // (Whether the lists differ only in maps, and so the water is made again only if the ground changes.)
             bool same_steps = old.steps.size() == recipe.steps.size();
             for (usize i = 0; same_steps && i < recipe.steps.size(); ++i) {
                 same_steps = old.steps[i].name == recipe.steps[i].name && old.steps[i].water == recipe.steps[i].water &&
                              world::recipe_steps_alike(old.steps[i], recipe.steps[i]);
             }
             std::vector<const world::RecipeChannel*> old_worked(old.steps.size(), nullptr), new_worked(recipe.steps.size(), nullptr);
             for (usize i = 0; i < old_prints.size(); ++i) old_areas.push_back(old_prints.area(i));
             for (usize i = 0; i < new_prints.size(); ++i) new_areas.push_back(new_prints.area(i));
             {
                 const auto reaching = [&cells, spacing](const world::RecipeFootprints& prints, usize i) {
                     return static_cast<usize>(std::count_if(cells.begin(), cells.end(), [&](CellCoord c) { return prints.on(i, c, spacing); }));
                 };
                 // The rivers, paths and erode steps the heights go through: those whose ground reaches the tiles made
                 // again (in the old list, of the steps that differ: the rest are taken from the new), and in the new
                 // list every river with water (its water and warnings are made from it, when the steps differ or
                 // the ground may change).
                 usize work = 0;
                 for (usize i = 0; i < recipe.steps.size(); ++i) {
                     const usize on = reaching(new_prints, i);
                     work += on * n * n;
                     if (on > 0 || (recipe.steps[i].kind == world::RecipeStepKind::river && recipe.steps[i].water && (!same_steps || !cells.empty()))) {
                         new_worked[i] = new_channels.at(i);
                     }
                 }
                 for (usize i = first; i < old.steps.size(); ++i) {
                     const usize on = reaching(old_prints, i);
                     work += on * n * n;
                     if (on > 0) old_worked[i] = old_channels.at(i);
                 }
                 work += new_channels.work();
                 if (old_channels.over() || new_channels.over() || work > k_max_recipe_work) return too_much(std::max(work, old_channels.work()));
             }
             // A river given downstream first: its ground rises along it, so its water lies as one flat pool.
             std::vector<std::string> rising;
             for (usize i = 0; i < new_worked.size(); ++i) {
                 const world::RecipeChannel* ch = new_worked[i];
                 if (recipe.steps[i].kind == world::RecipeStepKind::river && ch != nullptr && ch->samples.size() >= 2 &&
                     ch->samples.back().ground > ch->samples.front().ground + 0.5f) {
                     rising.push_back("steps[" + std::to_string(i) + "]");
                 }
             }
             // Where each step can move the ground at all. A river or path acts only within its
             // reach of its spline: the rest of its box (a long trail's is most of the map) gets
             // its heights back exactly (recipe_step_height), so the tiles and heights there are
             // not gone through for it: a trail's point dragged is its corridor's work, not its
             // box's, however many trails lie over the map. (The caps above count the cells along it, too.)
             struct Lies {
                 const world::RecipeArea* area = nullptr; // null: nowhere (off, or a spline not worked out)
                 const world::RecipeChannel* spline = nullptr; // null: all over its area
                 std::unordered_set<CellCoord, world::CellCoordHash> tiles; // a spline's: those it reaches, of `cells`
                 bool on(CellCoord c, double size, double spacing) const {
                     if (area == nullptr) return false;
                     if (spline != nullptr) return tiles.contains(c);
                     return area->touches(c.x * size, c.z * size, c.x * size + size - spacing, c.z * size + size - spacing);
                 }
             };
             // (Only the tiles of `cells` are asked about: a wide falloff's reach is clipped to their box.)
             CellCoord cells_low{0, 0}, cells_high{-1, -1};
             if (!cells.empty()) {
                 cells_low = cells_high = cells[0];
                 for (const CellCoord c : cells) {
                     cells_low = {std::min(cells_low.x, c.x), std::min(cells_low.z, c.z)};
                     cells_high = {std::max(cells_high.x, c.x), std::max(cells_high.z, c.z)};
                 }
             }
             const auto lie = [&](const world::GroundRecipe& r, const std::vector<const world::RecipeChannel*>& worked,
                                  const std::vector<world::RecipeArea>& areas) {
                 std::vector<Lies> out(r.steps.size());
                 for (usize i = 0; i < r.steps.size(); ++i) {
                     const world::RecipeStep& s = r.steps[i];
                     if (areas[i].nowhere()) continue;
                     Lies& l = out[i];
                     if (s.kind != world::RecipeStepKind::river && s.kind != world::RecipeStepKind::path) {
                         l.area = &areas[i];
                         continue;
                     }
                     // (Not worked out: recipe_step_height leaves the height as it is.)
                     const world::RecipeChannel* ch = worked[i];
                     if (ch == nullptr || ch->samples.size() < 2) continue;
                     l.area = &areas[i];
                     l.spline = ch;
                     // Each stretch's box grown by the reach holds every place within reach of it.
                     const auto tile = [size](double v, i32 low, i32 high) {
                         return static_cast<i32>(std::clamp(std::floor(v / size), static_cast<double>(low) - 1.0,
                                                            static_cast<double>(high) + 1.0));
                     };
                     i32 px0 = 0, px1 = -1, pz0 = 0, pz1 = -1;
                     for (usize k = 0; k + 1 < ch->samples.size(); ++k) {
                         const world::RecipeChannel::Sample &p = ch->samples[k], &q = ch->samples[k + 1];
                         const i32 x0 = std::max(tile(std::min(p.x, q.x) - ch->reach, cells_low.x, cells_high.x), cells_low.x);
                         const i32 x1 = std::min(tile(std::max(p.x, q.x) + ch->reach, cells_low.x, cells_high.x), cells_high.x);
                         const i32 z0 = std::max(tile(std::min(p.z, q.z) - ch->reach, cells_low.z, cells_high.z), cells_low.z);
                         const i32 z1 = std::min(tile(std::max(p.z, q.z) + ch->reach, cells_low.z, cells_high.z), cells_high.z);
                         if (x0 == px0 && x1 == px1 && z0 == pz0 && z1 == pz1) continue;
                         px0 = x0, px1 = x1, pz0 = z0, pz1 = z1;
                         for (i32 cz = z0; cz <= z1; ++cz) {
                             for (i32 cx = x0; cx <= x1; ++cx) l.tiles.insert(CellCoord{cx, cz});
                         }
                     }
                 }
                 return out;
             };
             const std::vector<Lies> new_lies = lie(recipe, new_worked, new_areas);
             const std::vector<Lies> old_lies = cells.empty() ? std::vector<Lies>(old.steps.size()) : lie(old, old_worked, old_areas);
             // The steps both lists end with alike (maps too), counted from the end: the same rule
             // of the place and the height under it in both, unless it is a river, path or erode
             // step that read other ground (what its channel was worked out from). Those that are
             // the same rule move nothing by themselves: where only they lie, both lists leave the
             // same height (a trail edited before ten others reworks its own corridor and those
             // of the trails it crosses, not all ten).
             usize last = 0;
             {
                 const usize shared = std::min(old.steps.size(), recipe.steps.size()) - first;
                 while (last < shared) {
                     const usize io = old.steps.size() - 1 - last, in = recipe.steps.size() - 1 - last;
                     if (!world::recipe_steps_alike(old.steps[io], recipe.steps[in]) || !same_map(old_maps[io], new_maps[in])) break;
                     ++last;
                 }
             }
             const auto same_rule = [&](usize from_end) {
                 if (from_end >= last) return false;
                 const world::RecipeChannel* was_channel = old_worked[old.steps.size() - 1 - from_end];
                 const world::RecipeChannel* now_channel = new_worked[recipe.steps.size() - 1 - from_end];
                 if (was_channel == nullptr || now_channel == nullptr || was_channel == now_channel) return was_channel == now_channel;
                 return was_channel->shapes_as(*now_channel);
             };
             // The steps that can make the lists differ: those from `first` on that are not the same rule.
             std::vector<u8> new_acts(recipe.steps.size(), 0), old_acts(old.steps.size(), 0);
             for (usize i = first; i < recipe.steps.size(); ++i) new_acts[i] = same_rule(recipe.steps.size() - 1 - i) ? 0 : 1;
             for (usize i = first; i < old.steps.size(); ++i) old_acts[i] = same_rule(old.steps.size() - 1 - i) ? 0 : 1;
             // A tile's steps: those lying on it, in order (a height there goes through these alone).
             const auto on_tile = [&](const std::vector<Lies>& lies, CellCoord c, usize from) {
                 std::vector<u32> here;
                 for (usize i = from; i < lies.size(); ++i) {
                     if (lies[i].on(c, size, spacing)) here.push_back(static_cast<u32>(i));
                 }
                 return here;
             };
             const auto acting = [](const std::vector<u32>& here, const std::vector<u8>& acts) {
                 return std::any_of(here.begin(), here.end(), [&acts](u32 i) { return acts[i] != 0; });
             };
             std::erase_if(cells, [&](CellCoord c) {
                 return t.find(c) != nullptr && !acting(on_tile(new_lies, c, first), new_acts) &&
                        !acting(on_tile(old_lies, c, first), old_acts);
             });
             std::sort(cells.begin(), cells.end(), [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
             std::shared_ptr<TileStates> before = keep(state, snapshot(t, cells, edit_jobs(state)));
             // (A wide falloff's reach is most of its box: asking where it ends costs more than it saves.)
             constexpr double k_wide_reach = 48.0;
             const auto acts_at = [](const std::vector<Lies>& lies, const std::vector<u32>& here, const std::vector<u8>& acts,
                                     double x, double z) {
                 for (const u32 i : here) {
                     if (acts[i] != 0 && lies[i].area->touches(x, z, x, z) &&
                         (lies[i].spline == nullptr || lies[i].spline->reach > k_wide_reach ||
                          world::recipe_channel_near(*lies[i].spline, x, z))) {
                         return true;
                     }
                 }
                 return false;
             };
             const auto through = [](const world::GroundRecipe& r, const std::vector<const world::HeightMap*>& maps,
                                             const std::vector<const world::RecipeChannel*>& worked, const std::vector<world::RecipeArea>& areas,
                                             const std::vector<u32>& here, usize from, usize to, double x, double z, float h) {
                 for (const u32 i : here) {
                     if (i < from) continue;
                     if (i >= to) break;
                     if (areas[i].touches(x, z, x, z)) {
                         h = world::recipe_step_height(r.steps[i], maps[i], x, z, h, worked[i]);
                     }
                 }
                 return h;
             };
             std::vector<CellCoord> changed;
             for (const CellCoord c : cells) {
                 const Terrain::Heights* was = t.find(c);
                 Terrain::Heights heights = was != nullptr ? *was : Terrain::Heights(n * n, 0.0f);
                 bool moved = was == nullptr;
                 const std::vector<u32> new_here = on_tile(new_lies, c, 0), old_here = on_tile(old_lies, c, first);
                 for (usize j = 0; j < n; ++j) {
                     for (usize i = 0; i < n; ++i) {
                         const double x = c.x * size + static_cast<double>(i) * spacing;
                         const double z = c.z * size + static_cast<double>(j) * spacing;
                         if (was != nullptr && (!area.touches(x, z, x, z) || (!acts_at(new_lies, new_here, new_acts, x, z) &&
                                                                              !acts_at(old_lies, old_here, old_acts, x, z)))) {
                             continue;
                         }
                         // The steps both lists start with give one height; from it, each list's own.
                         const float under = through(recipe, new_maps, new_worked, new_areas, new_here, 0, first, x, z, 0.0f);
                         const float to = through(recipe, new_maps, new_worked, new_areas, new_here, first, recipe.steps.size(), x, z, under);
                         float& h = heights[j * n + i];
                         if (std::isnan(h)) continue; // a hole stays one (Terrain, "Holes")
                         const float next = was == nullptr ? to
                                                           : h + (to - through(old, old_maps, old_worked, old_areas, old_here, first,
                                                                               old.steps.size(), x, z, under));
                         const float held = std::clamp(next, -world::k_max_terrain_height, world::k_max_terrain_height);
                         if (held != h) {
                             h = held;
                             moved = true;
                         }
                     }
                 }
                 if (moved) {
                     t.set(c, std::move(heights));
                     changed.push_back(c);
                 }
             }
             const auto warn_unseen = [&unseen, &rising](Json& out) {
                 if (!rising.empty()) {
                     out["rivers_running_uphill"] = rising;
                     out["warning_rivers"] = "the ground at these rivers' last points is higher than at their first: a "
                                             "river's path goes upstream first, or its water stands as one pool";
                 }
                 if (unseen.empty()) return;
                 out["maps_changed_unseen"] = unseen;
                 out["warning"] = "these maps changed (or went) while the scene was closed, so the difference between "
                                  "the map the ground was made with and the map now cannot be worked out: this call "
                                  "took the map as it is now for the one the ground was made with";
             };
             // The same steps and ground (at most the maps' marks differ, which are the editor's
             // bookkeeping): no undo step; the maps read are those the ground was made with.
             // The water the recipe's rivers carry, made again over the ground as it now is when the
             // recipe or the ground changed (the scene's other water kept as it is, and where they
             // come out the same, the list too).
             std::vector<world::Water> waters_after = state.scene.water;
             std::vector<std::string> water_left_out;
             bool waters_cut = false;
             if (!same_steps || !changed.empty()) {
                 const bool rivers = std::any_of(recipe.steps.begin(), recipe.steps.end(), [](const world::RecipeStep& s) {
                     return s.kind == world::RecipeStepKind::river && s.water;
                 });
                 std::vector<world::Water> mine, theirs;
                 std::vector<std::string> taken;
                 for (const world::Water& w : state.scene.water) {
                     if (w.from_recipe) {
                         mine.push_back(w);
                     } else {
                         theirs.push_back(w);
                         taken.push_back(w.name);
                     }
                 }
                 std::vector<world::Water> made;
                 if (rivers) {
                     world::RecipePrepared prepared; // (the rivers alone)
                     prepared.channels.resize(recipe.steps.size());
                     for (usize i = 0; i < recipe.steps.size(); ++i) {
                         if (recipe.steps[i].kind == world::RecipeStepKind::river && new_worked[i] != nullptr) prepared.channels[i] = *new_worked[i];
                     }
                     made = world::recipe_waters(recipe, prepared, t, taken,
                                                 &water_left_out);
                 }
                 if (made != mine) {
                     waters_after = std::move(theirs);
                     for (world::Water& w : made) {
                         if (waters_after.size() >= world::k_max_waters) {
                             waters_cut = true;
                             break;
                         }
                         waters_after.push_back(std::move(w));
                     }
                 }
             }
             const bool waters_change = waters_after != state.scene.water;
             const auto keep_new = [&](std::shared_ptr<const world::GroundRecipe> made) {
                 keep_old.recipe = nullptr;
                 files->kept = {std::move(made), now, new_channels.known()};
             };
             const auto recipe_water_json = [&state, &water_left_out, &waters_cut](Json& out) {
                 Json names = Json::array();
                 for (const world::Water& w : state.scene.water) {
                     if (w.from_recipe) names.push_back(w.name);
                 }
                 out["water"] = std::move(names);
                 if (waters_cut) {
                     out["warning_water"] = "the scene has room for " + std::to_string(world::k_max_waters) +
                                            " bodies of water: some of the rivers' water was left out";
                 }
                 if (!water_left_out.empty()) out["water_left_out"] = water_left_out;
             };
             if (same_steps && changed.empty() && !waters_change) {
                 if (!(old == recipe)) {
                     // The same ground, another look (a road's colour, a trail's paint): undoable all
                     // the same.
                     auto was = std::make_shared<const world::GroundRecipe>(old);
                     auto is = std::make_shared<const world::GroundRecipe>(recipe);
                     context.record(scene_change(
                         state, [&state, was] { state.scene.recipe = *was; }, [&state, is] { state.scene.recipe = *is; }));
                 }
                 keep_new(std::make_shared<const world::GroundRecipe>(recipe));
                 state.scene.recipe = recipe;
                 for (auto& [file, map] : now) files->scenes[generation][file] = map;
                 Json out = {{"tiles_changed", 0},
                             {"tiles_made", 0},
                             {"steps", recipe.steps.size()},
                             {"area", recipe_area_json(area)}};
                 recipe_water_json(out);
                 warn_unseen(out);
                 return CommandResult::success(std::move(out));
             }
             // (Undone, a map not seen as the ground was made is not remembered: asked again, it is told again.)
             for (const std::string& file : unseen) then[file] = nullptr;
             // (Only the tiles changed are kept for undo.)
             TileStates changed_before;
             for (const TileState& s : *before) {
                 if (std::binary_search(changed.begin(), changed.end(), s.cell,
                                        [](CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; })) {
                     changed_before.push_back(s);
                 }
             }
             before = keep(state, std::move(changed_before));
             auto after = keep(state, snapshot(t, changed));
             auto was = std::make_shared<const world::GroundRecipe>(old);
             auto is = std::make_shared<const world::GroundRecipe>(recipe);
             keep_new(is);
             auto maps_then = std::make_shared<const Maps>(std::move(then));
             auto maps_now = std::make_shared<const Maps>(std::move(now));
             // The files remembered go with the ground they made: a map of the other
             // side's that this side does not name is as it was on that side.
             const auto remember = [files, generation](const Maps& maps) {
                 Maps& kept = files->scenes[generation];
                 for (const auto& [file, map] : maps) {
                     if (map != nullptr) kept[file] = map; else kept.erase(file);
                 }
             };
             auto water_was = std::make_shared<const std::vector<world::Water>>(state.scene.water);
             auto water_is = std::make_shared<const std::vector<world::Water>>(std::move(waters_after));
             state.scene.recipe = recipe;
             if (waters_change) state.scene.water = *water_is;
             remember(*maps_now);
             context.record(ground_change(
                 state, nullptr, false,
                 [&state, before, was, maps_then, remember, water_was, waters_change] {
                     put_back(state.scene.terrain, *before, edit_jobs(state));
                     state.scene.recipe = *was;
                     if (waters_change) state.scene.water = *water_was;
                     remember(*maps_then);
                 },
                 [&state, after, is, maps_now, remember, water_is, waters_change] {
                     put_back(state.scene.terrain, *after, edit_jobs(state));
                     state.scene.recipe = *is;
                     if (waters_change) state.scene.water = *water_is;
                     remember(*maps_now);
                 }));
             Json out = {{"tiles_changed", changed.size() - added},
                         {"tiles_made", added},
                         {"steps", recipe.steps.size()},
                         {"area", recipe_area_json(area)}};
             out["heights"] = height_range(t, changed);
             recipe_water_json(out);
             warn_unseen(out);
             return CommandResult::success(std::move(out));
         }});

    add(registry, state,
        {"set_terrain_material",
         "Sets how the ground looks without layers (set_terrain_layers), and the far voxel "
         "world's colour with them: base_color (linear RGB) and roughness. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"base_color", {{"type", "array"},
                                {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}}},
                                {"minItems", 3},
                                {"maxItems", 3}}},
                {"roughness", number(0, 1, "0 mirror to 1 matte.")}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             world::TerrainMaterial& m = state.scene.terrain.material;
             const world::TerrainMaterial before = m;
             if (args.contains("base_color")) {
                 const Json& c = args["base_color"];
                 m.base_color = {c[0].get<float>(), c[1].get<float>(), c[2].get<float>()};
             }
             m.roughness = args.value("roughness", m.roughness);
             const world::TerrainMaterial after = m;
             context.record(whole_change(state, "terrain material", [&state, before] { state.scene.terrain.material = before; },
                                         [&state, after] { state.scene.terrain.material = after; }));
             return CommandResult::success(material_json(after));
         }});

    add(registry, state,
        {"set_terrain_layers",
         "Sets the ground's materials as layers stacked like paint: the first covers everywhere, "
         "each later one lies over those before it where the ground's slope and height are within "
         "its bands (fading at their edges), e.g. grass, then rock from 35 degrees, then snow above "
         "1500 m. Each has a colour, roughness and image files mapped by world position. Replaces "
         "all layers ([] for none: the plain base_color and roughness). The far voxel world, past "
         "where meshes are drawn, keeps the terrain material's base_color: set it "
         "(set_terrain_material) near the layers' look from afar. Undoable.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"layers"})},
              {"properties",
               {{"layers", {{"type", "array"},
                            {"items", layer_schema()},
                            {"maxItems", world::k_max_terrain_layers},
                            {"description", "Bottom first."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             std::vector<world::TerrainLayer> layers;
             for (const Json& j : args["layers"]) {
                 world::TerrainLayer l;
                 if (j.contains("base_color")) {
                     const Json& c = j["base_color"];
                     l.base_color = {c[0].get<float>(), c[1].get<float>(), c[2].get<float>()};
                 }
                 l.roughness = j.value("roughness", l.roughness);
                 l.tiling = j.value("tiling", l.tiling);
                 l.far_tiling = j.value("far_tiling", l.far_tiling);
                 l.patches = j.value("patches", l.patches);
                 if (j.contains("mud") && j["mud"].is_number()) l.mud = std::clamp(j["mud"].get<float>(), 0.0f, 1.0f);
                 l.min_slope = j.value("min_slope", l.min_slope);
                 l.max_slope = j.value("max_slope", l.max_slope);
                 l.slope_blend = j.value("slope_blend", l.slope_blend);
                 l.min_height = j.value("min_height", l.min_height);
                 l.max_height = j.value("max_height", l.max_height);
                 l.height_blend = j.value("height_blend", l.height_blend);
                 l.relief = j.value("relief", l.relief);
                 l.relief_map = j.value("relief_map", l.relief_map);
                 l.ground = world::ground_kind_from_string(j.value("ground", std::string("automatic")))
                                .value_or(world::GroundKind::automatic);
                 if (!l.relief_map.empty()) {
                     l.relief_map = MeshLibrary::normalize(l.relief_map);
                     // (One the layers name already is taken as it is, as their other images are.)
                     const std::vector<world::TerrainLayer>& now = state.scene.terrain.material.layers;
                     const bool named = std::any_of(now.begin(), now.end(), [&](const world::TerrainLayer& o) {
                         return o.relief_map == l.relief_map;
                     });
                     std::error_code ec;
                     if (!named && !std::filesystem::is_regular_file(path_from_utf8(l.relief_map), ec)) {
                         return CommandResult::failure("layers[" + std::to_string(layers.size()) +
                                                       "].relief_map: no such file: " + l.relief_map);
                     }
                 }
                 if (j.contains("maps")) {
                     // Images the layers name already are taken as they are
                     // (read back and sent again, even if a file has gone
                     // since); new ones must exist.
                     Json given = j["maps"];
                     for (const auto& [key, out] :
                          {std::pair<const char*, std::string*>{"base_color", &l.maps.base_color},
                           {"normal", &l.maps.normal},
                           {"roughness_metal", &l.maps.roughness_metal},
                           {"roughness", &l.maps.roughness},
                           {"occlusion", &l.maps.occlusion}}) {
                         if (!given.contains(key)) continue;
                         const std::string path = given[key].get<std::string>();
                         const auto named = [&](const world::TerrainLayer& o) {
                             return !path.empty() &&
                                    (o.maps.base_color == path || o.maps.normal == path || o.maps.roughness_metal == path ||
                                     o.maps.roughness == path || o.maps.occlusion == path);
                         };
                         const std::vector<world::TerrainLayer>& now = state.scene.terrain.material.layers;
                         if (std::any_of(now.begin(), now.end(), named)) {
                             *out = path;
                             given.erase(key);
                         }
                     }
                     if (given.contains("metallic") || given.contains("opacity")) {
                         return CommandResult::failure("layers[" + std::to_string(layers.size()) +
                                                       "].maps: metallic and opacity images have no place on the ground");
                     }
                     if (std::string bad = apply_maps(given, l.maps); !bad.empty()) {
                         return CommandResult::failure("layers[" + std::to_string(layers.size()) + "]." + bad);
                     }
                 }
                 layers.push_back(std::move(l));
             }
             world::TerrainMaterial& m = state.scene.terrain.material;
             const world::TerrainMaterial before = m;
             m.layers = std::move(layers);
             const world::TerrainMaterial after = m;
             context.record(whole_change(state, "terrain material", [&state, before] { state.scene.terrain.material = before; },
                                         [&state, after] { state.scene.terrain.material = after; }));
             return CommandResult::success(material_json(after));
         }});

    add(registry, state,
        {"set_terrain_layer_scan",
         "Makes a ground layer from a scan's folder (one image a channel, named by it: ..._Basecolor, _Normal, "
         "_Roughness, _AO, _Displacement; PNG or JPEG; the sharpest of each), at the scan's true size: the metres a "
         "repeat covers and how high its relief stands are read from the json beside the images (its `meta`: "
         "scanArea or physicalSize, and height), so nothing is looked up by hand. `layer` given: that layer takes "
         "the scan and keeps where it lies (its slope and height bands), its far tiling and patches, and nothing "
         "else of its look (its images go, its colour becomes white so the scan shows as painted, its roughness 1 "
         "under a roughness image); left out: a new layer over the rest, everywhere (it covers the layers under it "
         "until its bands are set or it is painted on instead). A folder holding several scans is refused: name one "
         "scan's own. Undoable. Returns the material, and in `scan` what was found and where the sizes came from.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", Json::array({"folder"})},
              {"properties",
               {{"folder", {{"type", "string"},
                            {"minLength", 1},
                            {"description", "The scan's folder, from the editor's working folder (its images may lie "
                                            "up to two folders down)."}}},
                {"layer", {{"type", "integer"},
                           {"minimum", 0},
                           {"maximum", world::k_max_terrain_layers - 1},
                           {"description", "The layer that takes the scan (its place in set_terrain_layers' list, 0 "
                                           "the first), or the count of layers for a new one. Left out: a new one."}}},
                {"tiling", number(0.05, 1000, "Metres a repeat covers, instead of the scan's own size.")},
                {"relief", number(0, world::k_max_terrain_relief,
                                  "Metres its relief stands, instead of the scan's own height (0: none).")},
                {"normal_green_down", {{"type", "boolean"},
                                       {"description", "The normal image was made for DirectX (green pointing down "
                                                       "the image). Default: as its name says (..._NormalDX), else "
                                                       "false."}}}}}},
         false,
         [&state](const Json& args, CommandContext& context) {
             world::TerrainMaterial& m = state.scene.terrain.material;
             const usize at = args.value("layer", m.layers.size());
             if (at > m.layers.size()) {
                 return CommandResult::failure("layer " + std::to_string(at) + ": there are only " +
                                               std::to_string(m.layers.size()) + " layers (that count adds one)");
             }
             if (at == world::k_max_terrain_layers) {
                 return CommandResult::failure("the ground has its " + std::to_string(world::k_max_terrain_layers) +
                                               " layers already: name the one that takes the scan (`layer`)");
             }
             std::string error;
             // (A path copied from a file window comes in quotes.)
             std::string folder = args["folder"].get<std::string>();
             const auto wrapped = [](char c) { return c == '"' || c == '\'' || c == ' ' || c == '\t'; };
             while (!folder.empty() && wrapped(folder.back())) folder.pop_back();
             folder.erase(0, static_cast<usize>(std::find_if_not(folder.begin(), folder.end(), wrapped) - folder.begin()));
             if (folder.empty()) return CommandResult::failure("folder: no folder named");
             const GroundScan scan = read_ground_scan(MeshLibrary::normalize(folder), error);
             if (!error.empty()) return CommandResult::failure(error);
             std::vector<std::string> notes = scan.notes;
             for (const std::string* path : {&scan.maps.base_color, &scan.maps.normal, &scan.maps.roughness,
                                             &scan.maps.roughness_metal, &scan.maps.occlusion, &scan.relief_map}) {
                 // (A scene keeps no longer path: saved, it would not load again.)
                 if (MeshLibrary::normalize(*path).size() > world::k_max_mesh_path_bytes) {
                     return CommandResult::failure("the path of " + *path + " is longer than a scene keeps (" +
                                                   std::to_string(world::k_max_mesh_path_bytes) + " bytes)");
                 }
             }
             const bool added = at == m.layers.size();
             world::TerrainLayer l = added ? world::TerrainLayer{} : m.layers[at];
             // The images as painted: the layer's own colour and roughness multiply them.
             l.base_color = {1.0f, 1.0f, 1.0f};
             // (A layer whose plain roughness stood under an image of its own gets the plain default
             // back when the scan brings no such image.)
             const bool had_roughness = !l.maps.roughness.empty() || !l.maps.roughness_metal.empty();
             const bool has_roughness = !scan.maps.roughness.empty() || !scan.maps.roughness_metal.empty();
             if (has_roughness) l.roughness = 1.0f;
             if (!has_roughness && had_roughness) l.roughness = world::TerrainLayer{}.roughness;
             l.maps = {};
             l.maps.base_color = MeshLibrary::normalize(scan.maps.base_color);
             if (!scan.maps.normal.empty()) l.maps.normal = MeshLibrary::normalize(scan.maps.normal);
             if (!scan.maps.roughness.empty()) l.maps.roughness = MeshLibrary::normalize(scan.maps.roughness);
             if (!scan.maps.roughness_metal.empty()) l.maps.roughness_metal = MeshLibrary::normalize(scan.maps.roughness_metal);
             if (!scan.maps.occlusion.empty()) l.maps.occlusion = MeshLibrary::normalize(scan.maps.occlusion);
             l.maps.normal_green_down = args.value("normal_green_down", scan.maps.normal_green_down);
             const char* tiling_from = added ? "default" : "kept";
             if (args.contains("tiling")) {
                 l.tiling = args["tiling"].get<float>();
                 tiling_from = "given";
             } else if (scan.tiling > 0.0f) {
                 l.tiling = scan.tiling;
                 tiling_from = "scan";
             }
             // The relief: never the height the layer had under another image (a height several
             // times a scan's own tears its stones' sides into streaks).
             const char* relief_from = "none";
             l.relief = 0.0f;
             l.relief_map = scan.relief_map.empty() ? std::string() : MeshLibrary::normalize(scan.relief_map);
             if (l.relief_map.empty()) {
                 if (args.value("relief", 0.0f) > 0.0f) notes.push_back("`relief` given, but there is no height image to lift the ground by: none set");
             } else if (args.contains("relief")) {
                 l.relief = args["relief"].get<float>();
                 relief_from = "given";
             } else if (scan.relief > 0.0f) {
                 l.relief = scan.relief;
                 relief_from = "scan";
             }
             const world::TerrainMaterial before = m;
             if (added) {
                 m.layers.push_back(std::move(l));
             } else {
                 m.layers[at] = std::move(l);
             }
             const world::TerrainMaterial after = m;
             context.record(whole_change(state, "terrain material", [&state, before] { state.scene.terrain.material = before; },
                                         [&state, after] { state.scene.terrain.material = after; }));
             Json out = material_json(after);
             out["scan"] = {{"layer", at},
                            {"added", added},
                            {"tiling", after.layers[at].tiling},
                            {"tiling_from", tiling_from},
                            {"relief", after.layers[at].relief},
                            {"relief_from", relief_from},
                            {"described_by", scan.described_by},
                            {"notes", notes}};
             return CommandResult::success(std::move(out));
         }});

    // (A setting of the view, not an edit of the ground: nothing is lifted for it.)
    const bool relief_added = registry.add(
        {"set_terrain_relief",
         "Settings of the ground's relief (the dense meshes near the camera that layers' relief images "
         "push up and down; set_terrain_layers): this machine's, not saved with the world. Only what is "
         "given changes. Returns them all.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"on", {{"type", "boolean"}, {"description", "false: every tile draws its own mesh (no relief is built or kept)."}}},
                {"detail",
                 {{"type", "integer"},
                  {"minimum", 1},
                  {"maximum", 16},
                  {"description",
                   "Vertices a height sample each way (default 6: a vertex every 11 cm on 1 m samples, about "
                   "300,000 triangles and 45 MB a tile; 4 for a weaker machine: under half both). Over 6, a tile "
                   "takes all of it only where the camera is within 24 m of it, half within 88 m and a quarter "
                   "beyond (never under 6): a vertex 6 cm apart is a pixel at 60 m. Refused where relief would "
                   "take over a quarter of the machine's memory (the answer's memory_mb: the most it takes)."}}},
                {"reach",
                 {{"type", "integer"},
                  {"minimum", 0},
                  {"maximum", 2},
                  {"description", "Tiles each way from the camera's that get relief (default 1: nine tiles; 0: its own alone)."}}},
                {"coarse_far",
                 {{"type", "boolean"},
                  {"description",
                   "Not relief's: whether tiles far from the camera are built from every 2nd, 4th or 8th height sample "
                   "where that shows well under a pixel wrong (default true: level ground far off takes a "
                   "fiftieth of the memory; false, to compare: every tile from every sample)."}}}}}},
         false,
         [&state](const Json& args, CommandContext&) {
             if (state.ground_relief == nullptr) return CommandResult::failure("the ground has no relief here");
             GroundRelief& g = *state.ground_relief;
             if (state.terrain_meshes != nullptr && args.contains("coarse_far")) {
                 const bool coarse = args["coarse_far"].get<bool>();
                 const world::Terrain& t = state.scene.terrain;
                 // (Every tile of every sample: the memory far tiles were spared. Before anything is set.)
                 if (!coarse && state.machine_memory != 0 && terrain_memory(t.size(), t.samples(), false) > state.machine_memory / 2) {
                     return CommandResult::failure("coarse_far: every tile of this ground from every sample would take over half this machine's memory");
                 }
                 state.terrain_meshes->coarse_far = coarse;
             }
             // Relief's own memory at these settings: a quarter of the machine's at most (refused before
             // anything of relief's is set, with the most detail that fits at that reach).
             const u32 detail = args.value("detail", g.detail);
             const i32 reach = args.value("reach", g.reach);
             const u32 samples = state.scene.terrain.samples();
             if (args.value("on", g.on) && state.machine_memory != 0 &&
                 relief_memory(detail, reach, samples) > state.machine_memory / 4) {
                 u32 most = 0;
                 for (u32 d = 1; d <= 16; ++d) {
                     if (relief_memory(d, reach, samples) <= state.machine_memory / 4) most = d;
                 }
                 char text[64];
                 std::snprintf(text, sizeof(text), "%.1f", static_cast<double>(relief_memory(detail, reach, samples)) /
                                                               static_cast<double>(u64{1} << 30));
                 return CommandResult::failure("relief at detail " + std::to_string(detail) + " and reach " + std::to_string(reach) +
                                               " would take about " + text + " GB, over a quarter of this machine's memory; at reach " +
                                               std::to_string(reach) + " the most detail that fits is " + std::to_string(most));
             }
             g.on = args.value("on", g.on);
             g.detail = detail;
             g.reach = reach;
             return CommandResult::success(Json{{"on", g.on}, {"detail", g.detail}, {"reach", g.reach},
                                                {"memory_mb", relief_memory(g.detail, g.reach, samples) >> 20}});
         }});
    GIANT_ASSERT(relief_added, "terrain command could not be registered");

    add(registry, state,
        {"get_terrain",
         "Describes the terrain: tiles, samples per tile side and their spacing, the cells it "
         "covers, the material, painted tiles, its meshes (tiles drawn, building: still being made), its roads (road meshes: tiles, meshes, waiting, built, triangles; stomp scars and thrown chunks while simulating; wear: tiles near the camera, their decals, those cleared by stomps this run). With "
         "points ([x, z] metres), the ground's height at each (null where there is no tile) and "
         "the painted weights (0 to 1) of layers 1 to 7 at the sample nearest it: "
         "use it to stand things on the ground. With cell, that tile's heights.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"properties",
               {{"points", {{"type", "array"},
                            {"items", point_schema("[x, z], metres.")},
                            {"maxItems", k_max_points}}},
                {"cell", {{"type", "array"},
                          {"items", {{"type", "integer"}, {"minimum", -2147483648.0}, {"maximum", 2147483647.0}}},
                          {"minItems", 2},
                          {"maxItems", 2}}}}}},
         true,
         [&state](const Json& args, CommandContext&) {
             const Terrain& t = state.scene.terrain;
             Json out = {{"tiles", t.size()}, {"samples", t.samples()}, {"spacing", t.spacing()},
                         {"material", material_json(t.material)}, {"painted_tiles", t.paints().size()},
                         {"memory_mb", terrain_memory(t.size(), t.samples(), state.terrain_meshes == nullptr || state.terrain_meshes->coarse_far) >> 20}};
             if (!t.empty()) {
                 CellCoord lo = t.tiles().begin()->first;
                 CellCoord hi = lo;
                 for (const auto& [c, h] : t.tiles()) {
                     lo = {std::min(lo.x, c.x), std::min(lo.z, c.z)};
                     hi = {std::max(hi.x, c.x), std::max(hi.z, c.z)};
                 }
                 out["first_cell"] = cell_json(lo);
                 out["last_cell"] = cell_json(hi);
             }
             if (state.terrain_meshes != nullptr) {
                 const TerrainMeshStats s = state.terrain_meshes->stats();
                 // Changes the meshes have not seen yet (they look once a frame) count too.
                 out["meshes"] = {{"tiles", s.tiles},
                                  {"building", s.building + t.untaken_changes()},
                                  {"built", s.built},
                                  {"triangles", s.triangles},
                                  {"coarse", s.coarse},
                                  {"restriding", s.restriding},
                                  {"coarse_far", state.terrain_meshes->coarse_far}};
             }
             if (state.road_meshes != nullptr) {
                 const RoadMeshStats s = state.road_meshes->stats();
                 out["roads"] = {{"tiles", s.tiles},   {"meshes", s.meshes},         {"waiting", s.waiting},
                                 {"built", s.built},   {"triangles", s.triangles}};
                 if (state.road_scars != nullptr) {
                     usize chunks = 0;
                     for (const RoadScar& r : state.road_scars->scars()) chunks += r.chunks.size();
                     out["roads"]["scars"] = state.road_scars->scars().size();
                     out["roads"]["chunks"] = chunks;
                 }
                 if (state.road_wear != nullptr) {
                     const RoadWearStats w = state.road_wear->stats();
                     out["roads"]["wear"] = {{"tiles", w.tiles}, {"decals", w.decals}, {"cleared", w.cleared}};
                 }
                 if (state.road_props != nullptr) {
                     const RoadPropsStats p = state.road_props->stats();
                     out["roads"]["props"] = {{"count", p.props}, {"wires", p.wires}, {"cells", p.cells},
                                              {"changed", p.changed}, {"makes", p.makes}, {"make_ms", p.make_ms}};
                 }
             }
             if (state.ground_relief != nullptr) {
                 const GroundReliefStats s = state.ground_relief->stats();
                 out["relief"] = {{"on", state.ground_relief->on},
                                  {"detail", state.ground_relief->detail},
                                  {"reach", state.ground_relief->reach},
                                  {"tiles", s.tiles},         {"building", s.building},
                                  {"held", s.held},
                                  {"images", s.images},       {"failed_images", s.failed},
                                  {"built", s.built},         {"triangles", s.triangles},
                                  {"last_build_ms", s.last_build_ms}, {"finest", s.finest}};
             }
             if (args.contains("points")) {
                 Json heights = Json::array();
                 for (const Json& p : args["points"]) {
                     const std::optional<double> h = t.height_at(p[0].get<double>(), p[1].get<double>());
                     heights.push_back(h ? Json(*h) : Json(nullptr));
                 }
                 out["heights"] = std::move(heights);
                 // The painted weights (0 to 1) of layers 1 to 7 at the sample nearest each
                 // point (null where there is no tile).
                 Json paint = Json::array();
                 for (const Json& p : args["points"]) {
                     const double x = p[0].get<double>(), z = p[1].get<double>();
                     // The tile holding the nearest sample (as the brush puts it); off
                     // the ground's samples (a tile with none past it), the tile the
                     // height comes from, its nearest sample in it.
                     if (!std::isfinite(x) || !std::isfinite(z) || !t.height_at(x, z)) {
                         paint.push_back(nullptr);
                         continue;
                     }
                     const auto n = static_cast<i64>(t.samples());
                     const auto global = [&](double v) {
                         return static_cast<i64>(std::clamp(std::round(v / t.spacing()), -9.0e15, 9.0e15));
                     };
                     const i64 gi = global(x), gj = global(z);
                     const auto cell_index = [n](i64 g) {
                         return static_cast<i32>(std::clamp<i64>(g >= 0 ? g / n : -((-g + n - 1) / n),
                                                                 std::numeric_limits<i32>::min(),
                                                                 std::numeric_limits<i32>::max()));
                     };
                     CellCoord c{cell_index(gi), cell_index(gj)};
                     if (t.find(c) == nullptr) {
                         const CellCoord in = world::cell_of({x, 0.0, z});
                         const i32 low = std::numeric_limits<i32>::min();
                         const i32 bx = in.x > low ? in.x - 1 : in.x, bz = in.z > low ? in.z - 1 : in.z;
                         const CellCoord candidates[4] = {in, {bx, in.z}, {in.x, bz}, {bx, bz}};
                         for (const CellCoord k : candidates) {
                             if (t.find(k) != nullptr) {
                                 c = k;
                                 break;
                             }
                         }
                     }
                     const auto local = [n](i64 g, i32 cell) {
                         return static_cast<usize>(std::clamp<i64>(g - i64{cell} * n, 0, n - 1));
                     };
                     Json w = Json::array();
                     const Terrain::Paint* tp = t.paint(c);
                     const usize i = local(gi, c.x);
                     const usize j = local(gj, c.z);
                     for (u32 l = 0; l < world::k_paintable_layers; ++l) {
                         const u8 v = tp != nullptr ? (*tp)[(j * t.samples() + i) * world::k_paint_channels + l] : u8{0};
                         w.push_back(static_cast<double>(v) / 255.0);
                     }
                     paint.push_back(std::move(w));
                 }
                 out["paint"] = std::move(paint);
             }
             if (args.contains("cell")) {
                 const CellCoord c{args["cell"][0].get<i32>(), args["cell"][1].get<i32>()};
                 const Terrain::Heights* h = t.find(c);
                 out["cell_heights"] = h != nullptr ? Json(*h) : Json(nullptr);
             }
             return CommandResult::success(std::move(out));
         }});
}

} // namespace giant::editor
