// Which ground cells (64 m) a step of the ground recipe can change: a river's
// or path's are those along its line, not all of the box round it. A road
// across a map is a few hundred cells of its many thousands, so moving one of
// its points loads and works through that strip alone.
#pragma once

#include "giant/world/cell.h"
#include "giant/world/ground_recipe.h"

#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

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

// (A river or path reaching further than this from its middle is most of its box: asked by that.)
inline constexpr double k_max_footprint_reach = 512.0; // metres
RecipeFootprint recipe_footprint(const RecipeStep& step);
RecipeFootprint recipe_footprint(const RecipeStep& step, const RecipeArea& area); // (area: its recipe_step_area)
// Where it reads the ground the steps before it leave (recipe_step_reads); `own`: its recipe_footprint.
RecipeFootprint recipe_reads_footprint(const RecipeStep& step, const RecipeFootprint& own);

// The footprints of a recipe's steps, each worked out when first asked for: in a list of hundreds of roads
// most are ruled out by their boxes. Points into the recipe, which must outlive it.
class RecipeFootprints {
public:
    explicit RecipeFootprints(const GroundRecipe& recipe);
    // As a recipe that begins with `change.first` steps of `old`'s and ends with `change.last` of them: theirs are shared.
    RecipeFootprints(const GroundRecipe& recipe, const RecipeFootprints& old, const RecipeChange& change);

    usize size() const { return m_steps.size(); }
    const RecipeArea& area(usize i) const { return m_steps[i]->area; }
    const RecipeFootprint& operator[](usize i) const; // stays where it is
    // Whether step `i` reaches the cell (RecipeFootprint::on).
    bool on(usize i, CellCoord cell, double spacing) const;

private:
    struct Step {
        const RecipeStep* step = nullptr;
        RecipeArea area;
        std::optional<RecipeFootprint> print;
    };
    std::vector<std::shared_ptr<Step>> m_steps;
};

} // namespace giant::world
