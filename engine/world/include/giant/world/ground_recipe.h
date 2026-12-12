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
#pragma once

#include "giant/core/types.h"
#include "giant/world/height_map.h"
#include "giant/world/terrain_brush.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::world {

enum class RecipeStepKind : u8 { import, stamp, noise, terrace, raise, flatten };
const char* recipe_step_kind_name(RecipeStepKind kind);
std::optional<RecipeStepKind> recipe_step_kind_of(std::string_view name);

constexpr usize k_max_recipe_steps = 64;
constexpr usize k_max_recipe_outline = 256;       // points
constexpr float k_max_recipe_falloff = 4096.0f;   // metres
constexpr float k_max_recipe_wavelength = 65536.0f; // metres
constexpr u32 k_max_recipe_octaves = 8;
constexpr usize k_max_recipe_name = 128;        // bytes
constexpr u32 k_max_recipe_seed = 2147483647u;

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
    float amount = 1.0f;
    float wavelength = 64.0f;
    u32 octaves = 4;
    u32 seed = 1;
    bool ridged = false;
    float sharpness = 0.8f;
    float height = 0.0f;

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

// How much of a step is taken at a place: 0 outside its area, `strength` well inside.
float recipe_step_weight(const RecipeStep& step, double x, double z);
// The height a step leaves at a place where the steps before it left `h`.
float recipe_step_height(const RecipeStep& step, const HeightMap* map, double x, double z, float h);
// The recipe's ground at a place, from `base` (the height under the first step).
float recipe_height(const GroundRecipe& recipe, RecipeMaps maps, double x, double z, float base = 0.0f);

// Smooth noise, -1 to 1, the same for the same place and seed on every machine (the file is
// built with no fused multiply-adds, which would differ between processors).
float recipe_noise(double x, double z, u32 seed);

} // namespace giant::world
