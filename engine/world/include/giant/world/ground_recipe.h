// The ground recipe: an ordered list of steps that makes the authored
// ground from height maps without ever changing them. Each step takes the
// height the steps before it left at a place and gives a new one, inside
// its area and fading at the area's edge, so a map can be swapped, a step
// moved or its numbers changed, and the ground follows; what was shaped
// by hand on top is kept (the editor adds the difference between the
// recipe as it was and as it is, GroundRecipe's delta).
//
// Steps: an imported height map laid over a rectangle (import: replaces
// the ground there; stamp: adds to it), noise, terraces, raising or
// sinking, and flattening to a height. Every step but import and stamp
// lies everywhere unless it has an outline (a polygon on the ground);
// import and stamp lie in their rectangle, cut by the outline if there is
// one. `falloff` metres inside the area's edge the step fades in.
//
// Rivers and paths follow a spline (`path`, points with a width each)
// and read the ground the steps before them leave along it. A river's
// water level never runs uphill (the best level that only falls, so it
// cuts through rises and fills dips as pools); each stretch is classed by
// how steeply its level falls (Montgomery and Buffington's channel types:
// pool-riffle, plane-bed, step-pool, cascade, and falls where it drops),
// and its bed is carved to match: pools and riffles, steps with plunge
// pools, a rough boulder bed, a pool at the foot of a fall. A path keeps
// a smoothed level along it, flat across, cut into slopes and built up
// over dips. Both fade into the ground over `falloff` metres past their
// edge, and only lower the ground beside them (a path also raises it).
// A path may carry a surface (roads.h): a trail, worn into the ground
// (sunk `dip` metres in its middle in place of the crown, painted with a
// ground layer, kept clear of grass), or a road.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/height_map.h"
#include "giant/world/material_maps.h"
#include "giant/world/road_prop_rules.h"
#include "giant/world/terrain_brush.h"
#include "giant/world/road_image.h"

#include <memory>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

enum class RecipeStepKind : u8 { import, stamp, noise, terrace, raise, flatten, river, path, erode };
const char* recipe_step_kind_name(RecipeStepKind kind);
std::optional<RecipeStepKind> recipe_step_kind_of(std::string_view name);

// What lies on a path: the ground shaped alone (plain), a trail worn into it, or a road.
enum class PathSurface : u8 { plain, trail, road };
const char* path_surface_name(PathSurface surface);
std::optional<PathSurface> path_surface_of(std::string_view name);

constexpr usize k_max_recipe_steps = 512; // (a county's roads and trails, each a step)
constexpr usize k_max_recipe_outline = 256;       // points
constexpr float k_max_recipe_falloff = 4096.0f;   // metres
constexpr float k_max_recipe_wavelength = 65536.0f; // metres
constexpr u32 k_max_recipe_octaves = 8;
constexpr usize k_max_recipe_name = 128;        // bytes
constexpr u32 k_max_recipe_seed = 2147483647u;
constexpr usize k_max_recipe_path = 1024;        // spline points of a river or path
constexpr double k_max_recipe_path_length = 65536.0; // metres along it
constexpr float k_max_recipe_path_width = 512.0f; // metres
constexpr double k_max_recipe_erode_side = 512.0; // metres: the most an erode step's outline spans each way
constexpr float k_max_path_edge = 16.0f;  // metres a trail's or road's paint fades over past its side
constexpr float k_max_path_dip = 2.0f;    // metres a trail sinks in its middle
constexpr float k_min_road_tiling = 0.1f, k_max_road_tiling = 1000.0f; // metres
constexpr float k_max_road_puddles = 2.0f;
// RecipeStep::road_dry_roughness, automatic: a roughness image whose mean is under k_road_glossy is
// a wet or polished surface's, and a dry road's comes to k_road_dry_roughness.
constexpr float k_road_glossy = 0.5f;
constexpr float k_road_dry_roughness = 0.8f;
// What a road's roughness image is shifted by on a dry road (added to every texel's value, so its
// detail stays): `dry` as RecipeStep::road_dry_roughness, `mean` the image's own mean (under 0, or
// not a number: not known, no shift).
constexpr float road_dry_shift(float dry, float mean) {
    if (!(mean >= 0.0f && mean <= 1.0f) || dry == 0.0f || !(dry <= 1.0f)) return 0.0f;
    if (dry > 0.0f) return dry - mean;
    return mean < k_road_glossy ? k_road_dry_roughness - mean : 0.0f;
}
constexpr float k_max_surfaced_path_width = 64.0f; // metres: a trail's or road's widest (a plain path: k_max_recipe_path_width)

// A point of a river's or path's spline, and its width there (metres, across).
struct RecipePathPoint {
    double x = 0.0;
    double z = 0.0;
    float width = 8.0f;
    bool operator==(const RecipePathPoint&) const = default;
};

// --- Baked stretches of a trail or road (bake_path): its procedural wear and the scatter its
// along-path layers place there, frozen as they were, kept in the scene and edited by hand no more
// by the rules (what lies past the stretches stays procedural). Each sits on the ground as it is
// when drawn (a decal's box fitted to it, an item stood on it), so a dent or a sculpt never leaves
// one floating. ---

inline constexpr usize k_max_baked_stretches = 1024;  // a path's
inline constexpr usize k_max_baked_decals = 65536;    // a path's, all its stretches
inline constexpr usize k_max_baked_items = 65536;     // a path's, all its stretches
inline constexpr usize k_max_baked_layers = 64;       // layer names a stretch's items name

// A wear decal frozen (RoadWear's): its middle on the ground, turned `yaw` (radians, about up) from
// +x, `along` by `across` metres; its stamp (render::DecalShape: 0 disc, 1 rectangle, 2 ring,
// 3 splat, 4 cracks, 6 a picture: the step's wear picture whose place in its list is `seed`), colour (linear, 0 to 4: a pale patch is brighter than its road), opacity, roughness, softness, hole depth (metres) and seed.
// A picture the wear lays along a trail or road (RecipeStep::wear_pictures): a scanned crack, a
// pothole, an oil stain, a tyre mark. Its maps as an image decal's (base colour cut out by its
// alpha or the opacity map, normal, roughness), `height_map` sinking it `depth` metres where it
// is black (level where it is `height_surface` or brighter). Each is `size` metres along (less
// by up to `spread` of it, by chance) and `aspect` times that across, one every `every` metres
// of path at wear 1 (fewer with less wear), turned any way up to `turn` (0: along the path, as a
// tyre mark; 1: any way).
inline constexpr usize k_max_wear_pictures = 16;
struct WearPicture {
    MaterialMaps maps;
    std::string height_map;
    float height_surface = 0.5f; // 0.01 to 1
    float depth = 0.0f;          // 0 to 2 metres
    float size = 1.5f;           // 0.1 to 16 metres
    float aspect = 1.0f;         // 0.1 to 10
    float spread = 0.3f;         // 0 to 0.9
    float every = 20.0f;         // 1 to 1000 metres
    float turn = 1.0f;           // 0 to 1
    Vec3 color{1.0f, 1.0f, 1.0f};
    float roughness = 0.8f;
    float opacity = 1.0f;
    bool operator==(const WearPicture&) const = default;
};

struct BakedDecal {
    double x = 0.0, z = 0.0;
    float yaw = 0.0f;
    float along = 1.0f, across = 1.0f;
    u32 shape = 0;
    Vec3 color{};
    float opacity = 1.0f, roughness = 0.8f, softness = 0.1f, depth = 0.0f;
    u32 seed = 0;
    bool operator==(const BakedDecal&) const = default;
};
// A scatter placement frozen: the stretch's layer (an index into its `layers`), that layer's item
// (an index), where it stands (on the ground there), its scale, turn about up (radians), lean
// (0 upright to 1 along the ground) and sink (metres at scale 1), as the layer placed it.
struct BakedItem {
    u32 layer = 0;
    u32 item = 0;
    double x = 0.0, z = 0.0;
    float scale = 1.0f, yaw = 0.0f, align = 0.0f, sink = 0.0f;
    bool operator==(const BakedItem&) const = default;
};
// [from, to) metres along the path's spline (recipe_path_spline's `along`), and what was there.
struct BakedStretch {
    double from = 0.0, to = 0.0;
    std::vector<BakedDecal> decals;
    std::vector<std::string> layers; // scatter layers by name
    std::vector<BakedItem> items;
    bool operator==(const BakedStretch&) const = default;
};
// Whether `along` lies in one of the stretches.
bool in_baked(std::span<const BakedStretch> baked, double along);

// A step's baked stretches, shared by its copies until one is edited (a whole path baked is
// thousands of things: the recipe is copied for undo, by the panel and the scatter's world, and
// those copies, and comparing them, cost nothing while the bake is the same).
class BakedStretches {
public:
    BakedStretches() = default;
    BakedStretches(std::vector<BakedStretch> list) {
        if (!list.empty()) m_list = std::make_shared<std::vector<BakedStretch>>(std::move(list));
    }
    const std::vector<BakedStretch>& list() const { return m_list ? *m_list : none(); }
    auto begin() const { return list().begin(); }
    auto end() const { return list().end(); }
    usize size() const { return list().size(); }
    bool empty() const { return list().empty(); }
    const BakedStretch& operator[](usize k) const { return list()[k]; }
    const BakedStretch& back() const { return list().back(); }
    // The list to change: this step's own (copied first while another step shares it).
    std::vector<BakedStretch>& edit() {
        if (!m_list) {
            m_list = std::make_shared<std::vector<BakedStretch>>();
        } else if (m_list.use_count() != 1) {
            m_list = std::make_shared<std::vector<BakedStretch>>(*m_list);
        }
        return *m_list;
    }
    void clear() { m_list.reset(); }
    // The same list, not a copy (alike for sure, without looking).
    bool shares(const BakedStretches& other) const { return m_list == other.m_list; }
    bool operator==(const BakedStretches& other) const { return m_list == other.m_list || list() == other.list(); }

private:
    static const std::vector<BakedStretch>& none() {
        static const std::vector<BakedStretch> empty;
        return empty;
    }
    std::shared_ptr<std::vector<BakedStretch>> m_list;
};

struct RecipeStep {
    std::string name; // the author's, shown in the editor (may be empty)
    RecipeStepKind kind = RecipeStepKind::raise;
    bool enabled = true;
    float strength = 1.0f;             // 0 to 1: how much of the step is taken
    std::vector<GroundPoint> outline;  // none, or 3 to k_max_recipe_outline points
    float falloff = 0.0f;              // metres inside the area's edge over which it fades in

    // import, stamp: the map `file` over [from, to] (its first row at
    // from's z, its first column at from's x), black at `low` and white at
    // `high` metres. Import sets the ground to that, stamp adds it.
    std::string file;
    GroundPoint from, to;
    float low = 0.0f;
    float high = 100.0f;
    // The mark (height_map_mark) of the map the ground was last made with, kept by the editor so
    // a map changed while the scene was closed is noticed; 0: not known. Not the step's making:
    // steps alike may differ in it.
    u64 made_with = 0;

    // noise: `amount` metres either side of the ground, its largest
    // features `wavelength` metres across, `octaves` layers each half as
    // large and half as high as the one before, as `seed` has them. Ridged:
    // sharp crests (1 - 2|n|) instead of rolling ground.
    // terrace: steps `amount` metres high (the ground at y = 0 on a step's
    // edge), `sharpness` 0 (a gentle wave) to 1 (flat treads, sheer risers).
    // raise: `amount` metres up (down if negative).
    // flatten: to `height` metres.
    // erode: rain wears the ground inside the outline: `amount` drops a square metre (0.05 to 4;
    // each carries soil from where it runs fast and leaves it where it slows), placed as `seed`
    // has them, so gullies cut into slopes and fans of soil gather below them.
    float amount = 1.0f;
    float wavelength = 64.0f;
    u32 octaves = 4;
    u32 seed = 1;
    bool ridged = false;
    float sharpness = 0.8f;
    float height = 0.0f;

    // river, path: the spline through `path` (upstream first for a river), 2 or more points.
    // river: `amount` metres of water over its bed (default 1). path: `amount` the steepest grade
    // it keeps, rise over run (0.01 to 1; it runs in the ground's own grade where that is gentler).
    std::vector<RecipePathPoint> path;
    // river: whether it carries water (recipe_water.h makes it); not part of the ground it makes.
    bool water = true;
    // path: what lies on it. A trail or road keeps dense foliage (grass) off it and paints ground
    // layer `layer` (1 to 7; 0: none) over it, fading over `edge` metres past its sides (the paint
    // is drawn, never stored: the terrain's own paint is untouched). A trail sinks `dip` metres
    // (0 to k_max_path_dip) in its middle, rising to its sides, in place of a road's crown.
    PathSurface surface = PathSurface::plain;
    u32 layer = 0;
    float edge = 0.75f;
    float dip = 0.12f;
    // A road's look (the mesh laid along it: roads.h): its colour (linear; multiplies the colour
    // map), roughness, and image maps (base_color, normal, roughness_metal, occlusion) laid
    // `road_tiling` metres a repeat along it and across.
    Vec3 road_color{0.045f, 0.045f, 0.05f};
    float road_roughness = 0.75f;
    MaterialMaps road_maps;
    float road_tiling = 4.0f;
    // How far a road's surface frays into the ground along its sides, 0 (a hard edge) to 1 (its
    // outermost strip, about a ground sample wide, fades into the ground's own shading under it
    // with a ragged outline; RoadMeshes marks the edge, the renderer blends). Not where its edge
    // lies on another road: roads join without a verge between them.
    float road_soft_edge = 1.0f;
    // How the weather lies on a road (a look: RoadMeshes and the renderer): how much water gathers
    // in its wheel tracks and along its sides (0: no more than on any ground, to k_max_road_puddles)
    // and how packed the snow is where wheels run (0: untouched, 1).
    float road_puddles = 1.0f;
    float road_snow_tracks = 1.0f;
    // What a road's roughness image comes to on a dry road, as a mean (a look: the renderer shifts
    // the image's values, their detail kept). Under 0, automatic: an image that reads as wet or
    // polished (a mean under k_road_glossy) is brought to k_road_dry_roughness, any other left
    // as it is. 0: as the image has it, whatever it is. Else the mean to bring it to, to 1.
    // Nothing without a roughness image; rain, ice and snow change the road after it.
    float road_dry_roughness = -1.0f;
    // What its images are of (road_image.h; the colour image tells, the others lie as it does): a
    // tile, or a picture of a whole road or half of one, and which way the road runs in it.
    RoadImageKind road_image = RoadImageKind::automatic;
    RoadImageWay road_image_way = RoadImageWay::automatic;
    // The picture taken the other way round across the road: a half's middle at its other side.
    bool road_image_flipped = false;
    // A picture's length along the road, metres (0: as long as leaves it unstretched on a road
    // of its width; a tile's is road_tiling).
    float road_image_length = 0.0f;
    // Where the road lies on another its picture's bare surface alone is drawn, no painted lines
    // or verges across the other road (false: the picture as it is).
    bool road_clear_crossings = true;
    // How worn a trail or road looks, 0 (new) to 1 (RoadWear: a road's cracks, patches and
    // potholes, a trail's ruts and mud holes, scattered along it, the same each time).
    float wear = 0.0f;
    // Pictures the wear lays along it too (none: its drawn cracks, patches and holes alone).
    std::vector<WearPicture> wear_pictures;
    // A trail's or road's baked stretches (above), in order along it, none overlapping: a look, not
    // the ground (recipe_steps_alike leaves them out).
    BakedStretches baked;
    // A trail's or road's roadside props (road_props.h): the rules standing kits along it (poles
    // with wires, signs, guard rails on bends and drops), and the props changed by hand. A look,
    // not the ground.
    std::vector<RoadPropRule> props;
    std::vector<RoadPropChange> prop_changes;

    // The same name, the same ground (recipe_steps_alike) and, with a map, the same mark.
    bool operator==(const RecipeStep& other) const;
};
// Whether two steps make the same ground: what their kind takes, and where they lie. Names, and
// numbers their kind does not use (which a file does not keep), do not count.
bool recipe_steps_alike(const RecipeStep& a, const RecipeStep& b);

// Why a step cannot be used (limits, a broken outline, an empty rectangle), or none.
std::optional<std::string> check_recipe_step(const RecipeStep& step);

struct GroundRecipe {
    std::vector<RecipeStep> steps; // in order; at most k_max_recipe_steps
    bool operator==(const GroundRecipe&) const = default;
};

// A rectangle on the ground (metres), or everywhere.
struct RecipeArea {
    bool everywhere = true;
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    bool nowhere() const { return !everywhere && (x1 < x0 || z1 < z0); }
    bool touches(double ax0, double az0, double ax1, double az1) const {
        return everywhere || (x1 >= x0 && z1 >= z0 && ax0 <= x1 && ax1 >= x0 && az0 <= z1 && az1 >= z0);
    }
    void add(const RecipeArea& other);
};
// Where a step can change the ground (its rectangle or its outline's box; a step turned off: nowhere,
// an empty rectangle with everywhere false).
RecipeArea recipe_step_area(const RecipeStep& step);
// Where a step reads the ground the steps before it leave (a river, path or erode step: a change
// there may move all of its area), or nowhere.
RecipeArea recipe_step_reads(const RecipeStep& step);
// How two recipes differ: the `first` steps of both are alike, and so are the `last` steps of both
// (never counting a step twice); the steps between, in either, are what changed.
struct RecipeChange {
    usize first = 0;
    usize last = 0;
};
RecipeChange recipe_change(const GroundRecipe& before, const GroundRecipe& after);
// Where two recipes' ground can differ: the areas of the steps between those they start with and
// those they end with alike (a later step alike in both is a rule of the place and the height
// under it, so it changes nothing outside them). Nowhere when they make the same ground.
RecipeArea recipe_changed_area(const GroundRecipe& before, const GroundRecipe& after);

// The maps a recipe's steps name, read already: `maps[i]` for `steps[i]` (null for a step that takes
// none, or whose file could not be read: such a step leaves the ground alone).
using RecipeMaps = std::span<const HeightMap* const>;

// How a stretch of river runs, by how steeply its water falls (Montgomery and Buffington 1997).
enum class ChannelType : u8 { pool, pool_riffle, plane_bed, step_pool, cascade, falls };
const char* channel_type_name(ChannelType type);
// The class of a stretch falling `slope` (rise over run): pool (still water, a lake in a dip)
// under 0.1%, pool-riffle under 1.5%, plane-bed under 3%, step-pool under 7.5%, cascade beyond;
// falls where it drops more steeply than 1 in 2.
ChannelType channel_type_of(double slope);

// A river or path worked out along its spline from the ground the steps before it leave
// (prepare_recipe): samples about a metre apart, upstream first. An erode step's worn ground.
struct RecipeChannel {
    struct Sample {
        double x = 0.0, z = 0.0;
        double along = 0.0;   // metres from the first point
        float width = 0.0f;
        float ground = 0.0f;  // the ground the steps before leave at the middle
        float level = 0.0f;   // river: its water; path: its surface
        float bed = 0.0f;     // river: its bed at the middle; path: its surface
        ChannelType type = ChannelType::plane_bed;
        float pool = 0.0f;    // river: how much it is a pool here (0 to 1, blended over a width)
        bool operator==(const Sample&) const = default;
    };
    std::vector<Sample> samples;
    // erode: what the rain did to the ground the steps before left, metres up (down where
    // negative), on a grid a metre apart from (x0, z0); none past it.
    struct Change {
        double x0 = 0.0, z0 = 0.0;
        u32 width = 0, height = 0;
        std::vector<float> metres;
        bool operator==(const Change&) const = default;
    };
    Change change;
    // Whether two channels shape the ground alike (their steps alike too: the same height from
    // the same height at every place).
    bool shapes_as(const RecipeChannel& other) const {
        return reach == other.reach && samples == other.samples && change == other.change;
    }
    // Nothing worked out (a step turned off, or not a river, path or erode).
    bool empty() const { return samples.empty() && change.metres.empty(); }
    // Stretches of one type: [from, to) sample indices.
    struct Stretch {
        usize from = 0, to = 0;
        ChannelType type = ChannelType::plane_bed;
        double slope = 0.0; // its water's fall over its length
    };
    std::vector<Stretch> stretches;
    double reach = 0.0; // half the widest width and the falloff: how far from the middle it acts
    // Samples by square of `bin` metres (the reach at least), for finding the spline near a place:
    // (the square's key, the sample), sorted, so only squares holding samples take room.
    double bin = 1.0;
    std::vector<std::pair<u64, u32>> squares;
};

// Whether a river's or path's channel may change the ground at (x, z): false only where no part
// of its spline lies within its reach (recipe_step_height then gives back the height it was
// given, exactly).
bool recipe_channel_near(const RecipeChannel& channel, double x, double z);

// A river's running samples that stand level with a pool's lake (its water within
// k_level_with_lake of the pool's last, lowest level), next to the pool and within
// k_lake_level_reach of it either side, not the river's first or last sample. The lake is not walled
// off from them (recipe_water): it spreads round the river there, where a wall would leave a dry
// ring round the river inside the lake. For each sample, the first
// sample of the pool whose lake it stands level with; samples.size() for none.
inline constexpr float k_level_with_lake = 0.05f;   // metres
inline constexpr double k_lake_level_reach = 200.0; // metres along the river
std::vector<usize> level_with_lake(const std::vector<RecipeChannel::Sample>& samples);

// What a recipe's rivers, paths and erode steps need, worked out once for many heights: `channels[i]`
// for one at `steps[i]`, empty for the other steps.
struct RecipePrepared {
    std::vector<RecipeChannel> channels;
};
// Works out every river, path and erode step (each sample reading the steps before it whose area
// reaches it: at most recipe_step_samples x its index heights through steps, and recipe_step_rain
// the drops' work); with `only`, just the steps it marks (the others are left empty, and leave the
// ground alone).
RecipePrepared prepare_recipe(const GroundRecipe& recipe, RecipeMaps maps, std::span<const u8> only = {});
// One step's channel (steps[i]), from the steps before it that reach it, `before`, in order, and their
// channels (null for one that has none): what prepare_recipe makes of each.
RecipeChannel recipe_channel(const GroundRecipe& recipe, RecipeMaps maps, usize i, std::span<const usize> before,
                             std::span<const RecipeChannel* const> channels);
// The spline a river or path follows (centripetal Catmull-Rom through its points), about a metre
// apart: where, metres along it, and its width there.
struct RecipePathSample {
    double x = 0.0, z = 0.0, along = 0.0;
    float width = 0.0f;
};
std::vector<RecipePathSample> recipe_path_spline(const std::vector<RecipePathPoint>& path);
// How many samples a river's or path's spline, or an erode step's grid, has (0 for other steps and
// those turned off).
usize recipe_step_samples(const RecipeStep& step);
// An erode step's drops times the most steps each runs (0 for other steps and those turned off).
usize recipe_step_rain(const RecipeStep& step);

// How much of a step is taken at a place: 0 outside its area, `strength` well inside.
float recipe_step_weight(const RecipeStep& step, double x, double z);
// The height a step leaves at a place where the steps before it left `h`. A river, path or erode step
// needs its channel (prepare_recipe's; without one it leaves the ground alone).
float recipe_step_height(const RecipeStep& step, const HeightMap* map, double x, double z, float h,
                         const RecipeChannel* channel = nullptr);
// The recipe's ground at a place, from `base` (the height under the first step; prepare_recipe
// works its rivers, paths and erode steps out from 0). Without `prepared`, it is worked out for this call: give
// it for more than a few heights of a recipe with rivers or paths.
float recipe_height(const GroundRecipe& recipe, RecipeMaps maps, double x, double z, float base = 0.0f,
                    const RecipePrepared* prepared = nullptr);

// Smooth noise, -1 to 1, the same for the same place and seed on every machine (the file is
// built with no fused multiply-adds, which would differ between processors).
float recipe_noise(double x, double z, u32 seed);

} // namespace giant::world
