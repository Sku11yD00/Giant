// A recipe's rivers, paths and erode steps worked out one at a time, when first asked for, and
// kept from one edit to the next: a road network's roads all read the ground those before them leave,
// so working out all of them again for one point moved costs the whole network, and nearly all of it
// comes out as it was.
#pragma once

#include "giant/world/recipe_footprint.h"

namespace giant::world {

class RecipeChannels {
public:
    using Channel = std::shared_ptr<const RecipeChannel>;

    // All three must outlive it. `most`: heights through steps (and the drops' work) it may work out in all.
    RecipeChannels(const GroundRecipe& recipe, RecipeMaps maps, const RecipeFootprints& prints, usize most);

    // Step `i`'s channel, known already.
    void give(usize i, Channel channel) { m_steps[i] = std::move(channel); }
    // Step `i` is `from`'s step `k`, on the same ground: the same channel, worked out there if need be.
    void same_as(usize i, RecipeChannels& from, usize k) { m_same[i] = {&from, k}; }

    // Null for a step that has none (off, or another kind), and for any once over().
    const RecipeChannel* at(usize i);
    // What is worked out so far, null where nothing is.
    const std::vector<Channel>& known() const { return m_steps; }
    // Asked for more than `most`: what it says is not to be used.
    bool over() const { return m_over; }
    usize work() const { return m_work; }

private:
    const GroundRecipe& m_recipe;
    RecipeMaps m_maps;
    const RecipeFootprints& m_prints;
    std::vector<Channel> m_steps;
    std::vector<std::pair<RecipeChannels*, usize>> m_same;
    usize m_most = 0, m_work = 0;
    bool m_over = false;
};

// Whether two river or path steps shape the ground by the same rule, whatever their lines: then
// recipe_moved says where they differ.
bool recipe_same_shaping(const RecipeStep& a, const RecipeStep& b);
// Where two such steps' ground can differ: the cells along the stretch of either line that is not the
// other's (its place, width, level and bed). Nowhere when they shape the ground alike. Differences
// of a float's last digits (a level is averaged from running sums) are none.
RecipeFootprint recipe_moved(const RecipeStep& was, const RecipeChannel& was_channel, const RecipeStep& now,
                             const RecipeChannel& now_channel);

} // namespace giant::world
