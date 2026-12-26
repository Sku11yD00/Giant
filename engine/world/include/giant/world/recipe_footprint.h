// Which ground cells (64 m) a step of the ground recipe can change: a river's
// or path's are those along its line, not all of the box round it. A road
// across a map is a few hundred cells of its many thousands, so moving one of
// its points loads and works through that strip alone.
#pragma once

#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"

#include <unordered_set>

namespace giant::world {

struct RecipeFootprint {
    RecipeArea area;    // the box of it (recipe_step_area)
    bool along = false; // a river's or path's: `cells`; else all of the box
    std::unordered_set<CellCoord, CellCoordHash> cells;

    // Whether it reaches a cell whose samples end `spacing` metres short of the next cell's.
    bool on(CellCoord cell, double spacing) const;
    // Whether they may share ground (never no when they do).
    bool meets(const RecipeFootprint& other) const;
};

RecipeFootprint recipe_footprint(const RecipeStep& step);
// Where it reads the ground the steps before it leave (recipe_step_reads); `own`: its recipe_footprint.
RecipeFootprint recipe_reads_footprint(const RecipeStep& step, const RecipeFootprint& own);

} // namespace giant::world
