// Baking a trail's or road's stretches (roads piece 7): bake_path freezes what the rules put on a
// stretch of a path step, its wear decals (RoadWear) and what its along-path scatter layers place
// there (rocks, roots, sticks), into the step itself (RecipeStep::baked), saved with the scene.
// A baked stretch is the same each time whatever later changes the rules (wear, a layer's graph,
// the path moved: its things stay where they were frozen); the rest of the path stays procedural;
// unbake_path hands a stretch back to the rules. Baked things stand on the ground as it is when
// drawn, so a sculpt or a kept crater never leaves them floating, and keep_damage takes away
// those a stomp crushed (the same rule as live: ScatterPlacer::crush, RoadWear's bowls), undoably.
#pragma once

#include "physics_state.h"
#include "scatter_placer.h"

#include "giant/ai/commands.h"
#include "giant/world/ground_recipe.h"
#include "giant/world/scene.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::editor {

struct EditorState;

// The path step a command names: `step` (its index in the recipe) or `name` (path_names), one of them; none (and why) otherwise.
std::optional<usize> named_path_step(const EditorState& state, const ai::Json& args, std::string& error);
// Puts `step` in the recipe at `k`, undoably: a look, the ground is not touched (recipe_steps_alike).
void put_path_step(EditorState& state, ai::CommandContext& context, usize k, world::RecipeStep step);

struct BakeCounts {
    std::vector<std::pair<double, double>> stretches; // added, [from, to) metres along
    usize decals = 0;
    usize items = 0;
};

// Bakes what lies on [from, to) metres along path step `step` of `scene`'s recipe and is not baked
// yet (the gaps between its baked stretches there become stretches), into `out` (a copy of that
// step, its stretches added in order). An error (nothing to bake, too much for the limits).
// `streamed`: an open world, whose ground not loaded refuses (what stands there cannot be known).
std::optional<std::string> bake_stretch(const world::Scene& scene, usize step, double from, double to, bool streamed,
                                        world::RecipeStep& out, BakeCounts& counts, const Vec3& tint = {1.0f, 1.0f, 1.0f});

// Takes away the baked things a run's dents crushed from the recipe's path steps, by the same
// rules as live: items the scatter's crushers lowered at least `deep` times their scale (trees and
// kits spared: ScatterPlacer::crush), decals wholly in the bowl of a dent the wear cleared by
// (RoadWear::dents). How many items and decals went; a step with none is left as it was (shared).
struct Crushed {
    usize items = 0;
    usize decals = 0;
};
Crushed crush_baked(world::GroundRecipe& recipe, std::span<const ScatterPlacer::Crusher> crushers,
                    std::span<const PhysicsState::DentMark> dents, std::span<const world::ScatterLayer> layers, float deep);

} // namespace giant::editor
