// The water a ground recipe's rivers carry (living-ground plan, piece 11b): each river step
// worked out by prepare_recipe gives river bodies along its running stretches, at its water's
// level, as wide as its channel is at that level, as fast as Manning's rule makes water of its
// depth on its fall; and a lake over each pool, its shore where the ground (as the recipe left
// it) rises over the pool's level across the river. Made again whenever the recipe changes.
#pragma once

#include "giant/world/ground_recipe.h"
#include "giant/world/scene.h"

#include <span>
#include <string>
#include <vector>

namespace giant::world {

// The water bodies `recipe`'s rivers carry over `terrain` (the ground once the recipe is laid):
// named after their step ("<name>" or "river <n>", then " 2", ... for more runs, " pool 1", ...;
// a name in `taken` or made already gets " (2)", " (3)", ...), all with from_recipe set; none where
// a river step has `water` off or is at less than full strength, nor where there is no ground under
// its middle (a river body stops there and begins again past it). A pool's lake is the basin its
// lowest level fills from its deepest point, the river's channel outside it walled off, looked for
// over the whole tiles at least 256 m round it. Bodies that could not be made (a lake too shallow,
// too big to look for, open to missing ground or the edge of what was looked at, ...) are named in
// `left_out`, with why.
std::vector<Water> recipe_waters(const GroundRecipe& recipe, const RecipePrepared& prepared, const Terrain& terrain,
                                 std::span<const std::string> taken = {}, std::vector<std::string>* left_out = nullptr);

} // namespace giant::world
