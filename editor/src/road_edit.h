// Changing one trail or road of the ground recipe: the commands set_path (its
// settings), change_path_point (its line) and remove_path, and what is under
// the pointer (a path, a prop beside it) for the viewport.
//
// Each command makes the recipe's list with that step changed and runs
// set_ground_recipe's work on it, in the same undo step: one place checks a
// recipe and moves the ground. (So they too fail with "loading ground" in an
// open world whose ground is not in yet: give them again.)
//
// Props changed by hand are named by their rule and slot, which count along the
// path: where a path's line changes, each change goes to the prop now nearest
// where it was, so a pole taken out stays out when a point far off is moved.
#pragma once

#include "editor_commands.h"
#include "viewport_pick.h"

#include "giant/ai/json.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/road_props.h"
#include "giant/world/terrain.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

class RoadProps;

// The recipe's steps as they are, for set_ground_recipe, each named by its index (`same_as`): to change,
// add or take out some of them. To be given at once: the indices are the recipe's now.
ai::Json kept_steps_json(const world::GroundRecipe& recipe);

// Each path step's name, no two alike (an empty string for the other steps): its own, or, where it has none or an
// earlier path has it too, one made from it ("Road 2"). What commands and the editor call it by.
std::vector<std::string> path_names(const world::GroundRecipe& recipe);
// The first free one for a new path ("Road 3").
std::string new_path_name(const world::GroundRecipe& recipe, world::PathSurface surface);

// `changes` of the path `was` carried over to `now` (its line, or its rules' numbers, differ):
// each goes to the place of its rule (wherever it is in the list now) nearest where its own was, if one is within half
// the rule's spacing (4 m at least) and no other change has it; else it is dropped, as is one of a rule that is
// gone. One whose place cannot be told, its ground not loaded, stays as it is.
std::vector<world::RoadPropChange> carry_prop_changes(const world::RecipeStep& was, const world::RecipeStep& now,
                                                      const world::Terrain& terrain);

// A path met by a ray, where it meets the ground.
struct PathHit {
    usize step = 0;      // in the recipe
    double along = 0.0;  // metres along its line
    double aside = 0.0;  // metres from its middle
    double distance = 0.0; // along the ray
    DVec3 point;
};

// Finds the path under the pointer. Keeps each path's line between calls, so asking every frame
// costs the ground's ray and a look at the boxes, not the splines.
class PathPicker {
public:
    // The path on whose width (`margin` metres more either side) the ray meets the ground; of
    // several, the one whose middle is nearest for its width.
    std::optional<PathHit> pick(const world::Scene& scene, const Ray& ray, double max_distance = 20000.0, double margin = 0.5);

private:
    struct Line {
        std::vector<world::RecipePathPoint> points;
        std::vector<world::RecipePathSample> samples;
        // The boxes of each k_run samples, so a long path is not gone through whole.
        struct Box {
            double x0, z0, x1, z1;
        };
        std::vector<Box> runs;
    };
    static constexpr usize k_run = 64;
    std::vector<Line> m_lines; // by step; empty for steps that are no path
};

// The roadside prop a ray meets first (by its kit's pieces, stood upright on the ground), or none.
// A prop is called by its road's name, its rule and its slot: "Road 2 / 0 / 14".
struct RoadPropName {
    std::string road;
    u32 rule = 0, slot = 0;
};
std::string road_prop_name(std::string_view road, u32 rule, u32 slot);
std::optional<RoadPropName> read_road_prop_name(std::string_view name);

// Where the prop of a path step's rule and slot stands by the recipe as it is (its kit left empty), or none:
// taken out, no such place, or left out for a road in its way.
std::optional<world::RoadPropPlace> road_prop_stands(const world::Scene& scene, usize step, u32 rule, u32 slot);

struct RoadPropHit {
    usize step = 0;
    u32 rule = 0, slot = 0;
    double distance = 0.0;
    DVec3 foot; // where it stands
};
std::optional<RoadPropHit> pick_road_prop(const world::Scene& scene, const MeshLibrary* meshes, const RoadProps& props, const Ray& ray,
                                          double max_distance = 2000.0);

// set_path, change_path_point, remove_path, place_road_prop, remove_road_prop. They run the work of
// set_ground_recipe and change_road_prop (looked up as they run).
void register_road_edit_commands(ai::CommandRegistry& registry, EditorState& state);

} // namespace giant::editor
