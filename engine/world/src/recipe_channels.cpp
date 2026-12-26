#include "giant/world/recipe_channels.h"

#include <algorithm>
#include <cmath>

namespace giant::world {

namespace {

bool lined(RecipeStepKind k) { return k == RecipeStepKind::river || k == RecipeStepKind::path; }

bool worked_out(const RecipeStep& s) {
    return (lined(s.kind) || s.kind == RecipeStepKind::erode) && s.enabled && s.strength > 0.0f;
}

bool same_sample(const RecipeChannel::Sample& a, const RecipeChannel::Sample& b) {
    // (To the last bit: a difference let pass is never made up, and a slow drag's would add up.)
    return a.x == b.x && a.z == b.z && a.width == b.width && a.level == b.level && a.bed == b.bed && a.pool == b.pool;
}

} // namespace

RecipeChannels::RecipeChannels(const GroundRecipe& recipe, RecipeMaps maps, const RecipeFootprints& prints, usize most)
    : m_recipe(recipe), m_maps(maps), m_prints(prints), m_steps(recipe.steps.size()), m_same(recipe.steps.size()), m_most(most) {}

const RecipeChannel* RecipeChannels::at(usize i) {
    const RecipeStep& step = m_recipe.steps[i];
    if (!worked_out(step) || m_over) return nullptr;
    if (m_steps[i] == nullptr && m_same[i].first != nullptr) {
        RecipeChannels& from = *m_same[i].first;
        (void)from.at(m_same[i].second);
        m_steps[i] = from.m_steps[m_same[i].second];
        m_over = from.m_over;
        if (m_over) return nullptr;
    }
    if (m_steps[i] == nullptr) {
        // The steps before it that can change the ground it reads, their channels first.
        const RecipeFootprint own = recipe_reads_footprint(step, m_prints[i]);
        const RecipeArea& reads = own.area;
        std::vector<usize> before;
        std::vector<const RecipeChannel*> channels;
        for (usize k = 0; k < i && !reads.nowhere(); ++k) {
            const RecipeArea& a = m_prints.area(k);
            if (a.nowhere() || !(reads.everywhere || a.touches(reads.x0, reads.z0, reads.x1, reads.z1)) || !m_prints[k].meets(own)) continue;
            before.push_back(k);
            channels.push_back(at(k));
        }
        // (A height through a river or path is about four plain ones' time.)
        m_work += 4 * recipe_step_samples(step) * before.size() + recipe_step_rain(step);
        m_over = m_over || m_work > m_most;
        if (m_over) return nullptr;
        m_steps[i] = std::make_shared<const RecipeChannel>(recipe_channel(m_recipe, m_maps, i, before, channels));
    }
    return m_steps[i]->empty() ? nullptr : m_steps[i].get();
}

bool recipe_same_shaping(const RecipeStep& a, const RecipeStep& b) {
    const bool trail = a.surface == PathSurface::trail;
    return lined(a.kind) && a.kind == b.kind && a.enabled == b.enabled && a.strength == b.strength && a.falloff == b.falloff &&
           (a.kind == RecipeStepKind::river || (trail == (b.surface == PathSurface::trail) && (!trail || a.dip == b.dip)));
}

RecipeFootprint recipe_moved(const RecipeStep& was, const RecipeChannel& was_channel, const RecipeStep& now, const RecipeChannel& now_channel) {
    RecipeFootprint out;
    out.area = {false, 0.0, 0.0, -1.0, -1.0};
    const std::vector<RecipeChannel::Sample>&a = was_channel.samples, &b = now_channel.samples;
    const double reach = std::max(was_channel.reach, now_channel.reach) + 1.0;
    if (a.size() < 2 || b.size() < 2 || reach > k_max_footprint_reach) {
        // (Too wide to be followed: all of both.)
        out.area.add(recipe_step_area(was));
        out.area.add(recipe_step_area(now));
        return out;
    }
    const usize shared = std::min(a.size(), b.size());
    usize first = 0, last = 0;
    while (first < shared && same_sample(a[first], b[first])) ++first;
    if (first == a.size() && first == b.size()) return out;
    while (last < shared - first && same_sample(a[a.size() - 1 - last], b[b.size() - 1 - last])) ++last;
    out.along = true;
    // (A place takes its height between two samples: the pieces with either end in the stretch that differs. In the
    // stretch the pieces alike in both are left out, so a road dipping under two others is two short stretches.)
    const bool paired = a.size() == b.size();
    for (const std::vector<RecipeChannel::Sample>* line : {&a, &b}) {
        const usize from = first > 0 ? first - 1 : 0, to = std::min(line->size() - 1, line->size() - last);
        i32 px0 = 0, px1 = -1, pz0 = 0, pz1 = -1;
        for (usize i = from; i < to; ++i) {
            if (paired && same_sample(a[i], b[i]) && same_sample(a[i + 1], b[i + 1])) continue;
            const RecipeChannel::Sample &p = (*line)[i], &q = (*line)[i + 1];
            const RecipeArea box{false, std::min(p.x, q.x) - reach, std::min(p.z, q.z) - reach, std::max(p.x, q.x) + reach, std::max(p.z, q.z) + reach};
            out.area.add(box);
            const auto cell = [](double v) { return static_cast<i32>(std::floor(v / k_cell_size)); };
            const i32 x0 = cell(box.x0), x1 = cell(box.x1), z0 = cell(box.z0), z1 = cell(box.z1);
            if (x0 == px0 && x1 == px1 && z0 == pz0 && z1 == pz1) continue;
            px0 = x0, px1 = x1, pz0 = z0, pz1 = z1;
            for (i32 z = z0; z <= z1; ++z) {
                for (i32 x = x0; x <= x1; ++x) out.cells.insert({x, z});
            }
        }
    }
    return out;
}

} // namespace giant::world
