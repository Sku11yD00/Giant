#include "giant/world/recipe_footprint.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

bool RecipeFootprint::on(CellCoord cell, double spacing) const {
    if (along) return cells.contains(cell);
    const double x = cell.x * k_cell_size, z = cell.z * k_cell_size;
    return area.touches(x, z, x + k_cell_size - spacing, z + k_cell_size - spacing);
}

bool RecipeFootprint::meets(const RecipeFootprint& other) const {
    if (area.nowhere() || other.area.nowhere()) return false;
    if (!area.everywhere && !other.area.everywhere && !area.touches(other.area.x0, other.area.z0, other.area.x1, other.area.z1)) return false;
    if (!along && !other.along) return true;
    if (!along) return other.meets(*this);
    if (other.along && other.cells.size() < cells.size()) return other.meets(*this);
    return std::any_of(cells.begin(), cells.end(), [&other](CellCoord c) { return other.on(c, 0.0); });
}

RecipeFootprint recipe_footprint(const RecipeStep& step) { return recipe_footprint(step, recipe_step_area(step)); }

RecipeFootprint recipe_footprint(const RecipeStep& step, const RecipeArea& area) {
    RecipeFootprint out;
    out.area = area;
    if ((step.kind != RecipeStepKind::river && step.kind != RecipeStepKind::path) || out.area.nowhere()) return out;
    float widest = 0.0f;
    for (const RecipePathPoint& p : step.path) widest = std::max(widest, p.width);
    // (recipe_step_area's reach. One so wide that it is most of its box is asked by the box.)
    const double reach = 0.5 * static_cast<double>(widest) + static_cast<double>(step.falloff) + 1.0;
    constexpr double k_widest = 512.0;
    if (reach > k_widest) return out;
    const std::vector<RecipePathSample> line = recipe_path_spline(step.path);
    if (line.size() < 2) return out;
    out.along = true;
    const auto cell = [](double v) { return static_cast<i32>(std::floor(v / k_cell_size)); };
    i32 px0 = 0, px1 = -1, pz0 = 0, pz1 = -1;
    for (usize i = 0; i + 1 < line.size(); ++i) {
        const RecipePathSample &a = line[i], &b = line[i + 1];
        const i32 x0 = cell(std::min(a.x, b.x) - reach), x1 = cell(std::max(a.x, b.x) + reach);
        const i32 z0 = cell(std::min(a.z, b.z) - reach), z1 = cell(std::max(a.z, b.z) + reach);
        if (x0 == px0 && x1 == px1 && z0 == pz0 && z1 == pz1) continue;
        px0 = x0, px1 = x1, pz0 = z0, pz1 = z1;
        for (i32 z = z0; z <= z1; ++z) {
            for (i32 x = x0; x <= x1; ++x) out.cells.insert({x, z});
        }
    }
    return out;
}

RecipeFootprint recipe_reads_footprint(const RecipeStep& step, const RecipeFootprint& own) {
    if (step.kind == RecipeStepKind::river || step.kind == RecipeStepKind::path) return own;
    RecipeFootprint out;
    out.area = recipe_step_reads(step);
    return out;
}

RecipeFootprints::RecipeFootprints(const GroundRecipe& recipe) {
    m_steps.reserve(recipe.steps.size());
    for (const RecipeStep& s : recipe.steps) m_steps.push_back(std::make_shared<Step>(Step{&s, recipe_step_area(s), {}}));
}

RecipeFootprints::RecipeFootprints(const GroundRecipe& recipe, const RecipeFootprints& old, const RecipeChange& change) {
    const usize n = recipe.steps.size();
    m_steps.reserve(n);
    for (usize i = 0; i < n; ++i) {
        const RecipeStep& s = recipe.steps[i];
        if (i < change.first) {
            m_steps.push_back(old.m_steps[i]);
        } else if (n - i <= change.last) {
            m_steps.push_back(old.m_steps[old.size() - (n - i)]);
        } else {
            m_steps.push_back(std::make_shared<Step>(Step{&s, recipe_step_area(s), {}}));
        }
    }
}

const RecipeFootprint& RecipeFootprints::operator[](usize i) const {
    Step& s = *m_steps[i];
    if (!s.print) s.print = recipe_footprint(*s.step, s.area);
    return *s.print;
}

bool RecipeFootprints::on(usize i, CellCoord cell, double spacing) const {
    const double x = cell.x * k_cell_size, z = cell.z * k_cell_size;
    return m_steps[i]->area.touches(x, z, x + k_cell_size, z + k_cell_size) && (*this)[i].on(cell, spacing);
}

} // namespace giant::world
