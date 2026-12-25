// The ground recipe: steps that make the ground from height maps, their areas and fades.
#include "giant/world/ground_recipe.h"
#include "giant/world/recipe_water.h"
#include "giant/world/scene.h"
#include "giant/world/water.h"

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::world;

namespace {
bool near(float a, float b, float within = 1.0e-4f) { return std::abs(a - b) <= within; }

// A map 3 x 3: black on its left column, white on its right.
HeightMap ramp() {
    HeightMap m;
    m.width = 3;
    m.height = 3;
    m.values = {0.0f, 0.5f, 1.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.5f, 1.0f};
    return m;
}

RecipeStep import_step() {
    RecipeStep s;
    s.kind = RecipeStepKind::import;
    s.file = "ramp.pgm";
    s.from = {0.0, 0.0};
    s.to = {100.0, 100.0};
    s.low = 10.0f;
    s.high = 30.0f;
    return s;
}

std::vector<GroundPoint> square(double x0, double z0, double x1, double z1) {
    return {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
}
} // namespace

GIANT_TEST("ground recipe: an import lays its map over its rectangle and leaves the ground outside alone; a stamp adds") {
    const HeightMap map = ramp();
    RecipeStep s = import_step();
    GIANT_CHECK(!check_recipe_step(s));
    GIANT_CHECK(near(recipe_step_height(s, &map, 0.0, 50.0, 5.0f), 10.0f));
    GIANT_CHECK(near(recipe_step_height(s, &map, 50.0, 50.0, 5.0f), 20.0f));
    GIANT_CHECK(near(recipe_step_height(s, &map, 100.0, 50.0, 5.0f), 30.0f));
    GIANT_CHECK(near(recipe_step_height(s, &map, 101.0, 50.0, 5.0f), 5.0f));
    GIANT_CHECK(near(recipe_step_height(s, &map, 50.0, -1.0, 5.0f), 5.0f));
    // No map read: the ground stays.
    GIANT_CHECK(near(recipe_step_height(s, nullptr, 50.0, 50.0, 5.0f), 5.0f));
    // Turned the other way: from and to swapped on x.
    RecipeStep back = s;
    back.from.x = 100.0;
    back.to.x = 0.0;
    GIANT_CHECK(near(recipe_step_height(back, &map, 0.0, 50.0, 5.0f), 30.0f));
    s.kind = RecipeStepKind::stamp;
    GIANT_CHECK(near(recipe_step_height(s, &map, 50.0, 50.0, 5.0f), 25.0f));
}

GIANT_TEST("ground recipe: a step fades in over its falloff inside its outline, and is cut by it") {
    RecipeStep s;
    s.kind = RecipeStepKind::raise;
    s.amount = 8.0f;
    s.outline = square(0.0, 0.0, 40.0, 40.0);
    s.falloff = 10.0f;
    GIANT_CHECK(!check_recipe_step(s));
    GIANT_CHECK(recipe_step_weight(s, -1.0, 20.0) == 0.0f);
    GIANT_CHECK(near(recipe_step_weight(s, 0.0, 20.0), 0.0f));
    GIANT_CHECK(near(recipe_step_weight(s, 5.0, 20.0), 0.5f));
    GIANT_CHECK(near(recipe_step_weight(s, 10.0, 20.0), 1.0f));
    GIANT_CHECK(near(recipe_step_weight(s, 20.0, 20.0), 1.0f));
    GIANT_CHECK(near(recipe_step_height(s, nullptr, 20.0, 20.0, 1.0f), 9.0f));
    GIANT_CHECK(near(recipe_step_height(s, nullptr, 5.0, 20.0, 1.0f), 5.0f));
    s.strength = 0.25f;
    GIANT_CHECK(near(recipe_step_height(s, nullptr, 20.0, 20.0, 1.0f), 3.0f));
    s.enabled = false;
    GIANT_CHECK(near(recipe_step_height(s, nullptr, 20.0, 20.0, 1.0f), 1.0f));
    // An import cut by an outline lies only where both do.
    const HeightMap map = ramp();
    RecipeStep cut = import_step();
    cut.outline = square(40.0, 40.0, 200.0, 200.0);
    GIANT_CHECK(near(recipe_step_height(cut, &map, 50.0, 50.0, 5.0f), 20.0f));
    GIANT_CHECK(near(recipe_step_height(cut, &map, 30.0, 50.0, 5.0f), 5.0f));
    GIANT_CHECK(near(recipe_step_height(cut, &map, 150.0, 150.0, 5.0f), 5.0f));
    const RecipeArea area = recipe_step_area(cut);
    GIANT_CHECK(!area.everywhere && area.x0 == 40.0 && area.x1 == 100.0 && area.z0 == 40.0 && area.z1 == 100.0);
}

GIANT_TEST("ground recipe: flatten, terrace and noise shape what lies under them") {
    RecipeStep flat;
    flat.kind = RecipeStepKind::flatten;
    flat.height = 12.0f;
    GIANT_CHECK(near(recipe_step_height(flat, nullptr, 3.0, 4.0, -7.0f), 12.0f));
    RecipeStep terrace;
    terrace.kind = RecipeStepKind::terrace;
    terrace.amount = 4.0f;
    terrace.sharpness = 1.0f;
    GIANT_CHECK(!check_recipe_step(terrace));
    GIANT_CHECK(near(recipe_step_height(terrace, nullptr, 0.0, 0.0, 9.0f), 8.0f, 1.0e-3f));
    GIANT_CHECK(near(recipe_step_height(terrace, nullptr, 0.0, 0.0, 11.9f), 8.0f, 1.0e-3f));
    GIANT_CHECK(near(recipe_step_height(terrace, nullptr, 0.0, 0.0, -1.0f), -4.0f, 1.0e-3f));
    terrace.sharpness = 0.5f; // (the riser over the step's upper half; never off the ground by a step)
    for (float h = -9.0f; h < 9.0f; h += 0.37f) {
        const float t = recipe_step_height(terrace, nullptr, 0.0, 0.0, h);
        GIANT_CHECK(std::abs(t - h) <= 4.0f);
        GIANT_CHECK(recipe_step_height(terrace, nullptr, 0.0, 0.0, h + 0.1f) >= t - 1.0e-4f); // (never downhill)
    }
    RecipeStep noise;
    noise.kind = RecipeStepKind::noise;
    noise.amount = 5.0f;
    noise.wavelength = 32.0f;
    GIANT_CHECK(!check_recipe_step(noise));
    float low = 0.0f, high = 0.0f, step = 0.0f;
    for (double x = 0.0; x < 400.0; x += 1.0) {
        const float h = recipe_step_height(noise, nullptr, x, 17.0, 0.0f);
        GIANT_CHECK(std::abs(h) <= 5.0f);
        low = std::min(low, h);
        high = std::max(high, h);
        step = std::max(step, std::abs(h - recipe_step_height(noise, nullptr, x + 1.0, 17.0, 0.0f)));
        GIANT_CHECK(h == recipe_step_height(noise, nullptr, x, 17.0, 0.0f)); // (the same each time)
    }
    GIANT_CHECK(high - low > 2.0f); // (hills, not a plain)
    GIANT_CHECK(step < 1.5f);       // (smooth: no jump between samples a metre apart)
    RecipeStep other = noise;
    other.seed = 2;
    GIANT_CHECK(recipe_step_height(other, nullptr, 40.0, 17.0, 0.0f) != recipe_step_height(noise, nullptr, 40.0, 17.0, 0.0f));
}

GIANT_TEST("ground recipe: steps run in order; swapping the map keeps the steps on top") {
    HeightMap map = ramp();
    GroundRecipe recipe;
    recipe.steps.push_back(import_step());
    RecipeStep pad;
    pad.kind = RecipeStepKind::flatten;
    pad.height = 50.0f;
    pad.outline = square(60.0, 60.0, 80.0, 80.0);
    recipe.steps.push_back(pad);
    RecipeStep lift;
    lift.kind = RecipeStepKind::raise;
    lift.amount = 2.0f;
    recipe.steps.push_back(lift);
    const HeightMap* maps[] = {&map, nullptr, nullptr};
    GIANT_CHECK(near(recipe_height(recipe, maps, 50.0, 50.0), 22.0f));
    GIANT_CHECK(near(recipe_height(recipe, maps, 70.0, 70.0), 52.0f));
    GIANT_CHECK(near(recipe_height(recipe, maps, 500.0, 500.0, 1.0f), 3.0f));
    for (float& v : map.values) v = 1.0f - v; // (another map)
    GIANT_CHECK(near(recipe_height(recipe, maps, 0.0, 50.0), 32.0f));
    GIANT_CHECK(near(recipe_height(recipe, maps, 70.0, 70.0), 52.0f));
}

GIANT_TEST("ground recipe: what two recipes can differ in is the changed steps' ground") {
    GroundRecipe a;
    a.steps.push_back(import_step());
    RecipeStep pad;
    pad.kind = RecipeStepKind::flatten;
    pad.outline = square(60.0, 60.0, 80.0, 80.0);
    a.steps.push_back(pad);
    RecipeStep terrace;
    terrace.kind = RecipeStepKind::terrace;
    a.steps.push_back(terrace);
    const RecipeArea same = recipe_changed_area(a, a);
    GIANT_CHECK(!same.everywhere && !same.touches(-1.0e9, -1.0e9, 1.0e9, 1.0e9));
    GroundRecipe b = a;
    b.steps[1].outline = square(70.0, 60.0, 95.0, 80.0); // (the pad moved)
    const RecipeArea moved = recipe_changed_area(a, b);
    GIANT_CHECK(!moved.everywhere && moved.x0 == 60.0 && moved.x1 == 95.0 && moved.z0 == 60.0 && moved.z1 == 80.0);
    GIANT_CHECK(moved.touches(90.0, 70.0, 200.0, 200.0) && !moved.touches(0.0, 0.0, 59.0, 59.0));
    b = a;
    b.steps[2].amount = 3.0f; // (a step that lies everywhere)
    GIANT_CHECK(recipe_changed_area(a, b).everywhere);
    b = a;
    b.steps.pop_back();
    GIANT_CHECK(recipe_changed_area(a, b).everywhere);
    b = a;
    b.steps[1].enabled = false; // (turned off: its ground as it was)
    const RecipeArea off = recipe_changed_area(a, b);
    GIANT_CHECK(!off.everywhere && off.x0 == 60.0 && off.x1 == 80.0);
}

GIANT_TEST("ground recipe: steps out of their limits are refused") {
    RecipeStep s;
    s.strength = 1.5f;
    GIANT_CHECK(check_recipe_step(s).has_value());
    s = {};
    s.outline = {{0.0, 0.0}, {1.0, 1.0}};
    GIANT_CHECK(check_recipe_step(s).has_value());
    s = import_step();
    s.to.x = s.from.x;
    GIANT_CHECK(check_recipe_step(s).has_value());
    s = import_step();
    s.file.clear();
    GIANT_CHECK(check_recipe_step(s).has_value());
    s = {};
    s.kind = RecipeStepKind::noise;
    s.octaves = 0;
    GIANT_CHECK(check_recipe_step(s).has_value());
    s = {};
    s.kind = RecipeStepKind::terrace;
    s.amount = 0.0f;
    GIANT_CHECK(check_recipe_step(s).has_value());
    // As far out as the world reaches (k_world_reach), and no farther.
    s = {};
    s.outline = {{9.0e7, -9.0e7}, {9.0e7 + 50.0, -9.0e7}, {9.0e7, -9.0e7 + 50.0}};
    GIANT_CHECK(!check_recipe_step(s));
    s.outline[1].x = k_world_reach + 1.0;
    GIANT_CHECK(check_recipe_step(s).has_value());
    for (const char* name : {"import", "stamp", "noise", "terrace", "raise", "flatten", "river", "path"}) {
        const auto kind = recipe_step_kind_of(name);
        GIANT_CHECK(kind.has_value() && std::string(recipe_step_kind_name(*kind)) == name);
    }
    GIANT_CHECK(!recipe_step_kind_of("weather").has_value());
}

GIANT_TEST("ground recipe: a scene and a world's index keep the recipe as text, each step with what its kind takes") {
    Scene scene;
    scene.recipe.steps.push_back(import_step());
    scene.recipe.steps.back().name = "the valley";
    RecipeStep stamp = import_step();
    stamp.kind = RecipeStepKind::stamp;
    stamp.file = "hill.r16";
    stamp.falloff = 12.0f;
    stamp.strength = 0.5f;
    stamp.outline = square(10.0, 10.0, 90.0, 90.0);
    scene.recipe.steps.push_back(stamp);
    RecipeStep noise;
    noise.kind = RecipeStepKind::noise;
    noise.amount = 3.0f;
    noise.wavelength = 48.0f;
    noise.octaves = 5;
    noise.seed = 77;
    noise.ridged = true;
    scene.recipe.steps.push_back(noise);
    RecipeStep terrace;
    terrace.kind = RecipeStepKind::terrace;
    terrace.amount = 2.5f;
    terrace.sharpness = 0.6f;
    terrace.enabled = false;
    scene.recipe.steps.push_back(terrace);
    RecipeStep sink;
    sink.kind = RecipeStepKind::raise;
    sink.amount = -4.0f;
    scene.recipe.steps.push_back(sink);
    RecipeStep pad;
    pad.kind = RecipeStepKind::flatten;
    pad.height = 31.5f;
    scene.recipe.steps.push_back(pad);
    const std::string text = save_scene(scene);
    GIANT_CHECK(text.find("\"ground_recipe\"") != std::string::npos);
    Scene loaded;
    const auto error = load_scene(text, loaded);
    GIANT_CHECK(!error.has_value());
    GIANT_CHECK(loaded.recipe == scene.recipe);
    GIANT_CHECK(save_scene(loaded) == text);
    // No recipe: no key.
    GIANT_CHECK(save_scene(Scene{}).find("ground_recipe") == std::string::npos);
    // A step its kind's limits refuse, an unknown kind and a key that is not the kind's fail to load.
    for (const char* bad : {R"("ground_recipe": [{"kind": "erode"}])",
                            R"("ground_recipe": [{"kind": "terrace", "amount": 0.0}])",
                            R"("ground_recipe": [{"kind": "raise", "amount": 1.0, "height": 2.0}])",
                            R"("ground_recipe": [{"kind": "import", "file": "a.pgm", "from": [0, 0], "to": [0, 9]}])"}) {
        std::string broken = save_scene(Scene{});
        broken.insert(broken.rfind('}'), std::string(",\n") + bad + "\n");
        Scene none;
        GIANT_CHECK(load_scene(broken, none).has_value());
    }
    WorldIndex index;
    index.recipe = scene.recipe;
    WorldIndex back;
    GIANT_CHECK(!load_world_index(save_world_index(index), back).has_value());
    GIANT_CHECK(back.recipe == scene.recipe);
}

GIANT_TEST("ground recipe: noise is the same numbers on every machine; names and seeds a file cannot hold are refused") {
    GIANT_CHECK(recipe_noise(0.37, 1.91, 1) == -0.242459714f);
    GIANT_CHECK(recipe_noise(-123.456, 789.012, 77) == 0.0139662661f);
    // (A place where a fused multiply-add gives another last digit, -1.45594604e-05.)
    GIANT_CHECK(recipe_noise(-1018.5212959639389, 3511.562345940114, 3) == -1.45594595e-05f);
    RecipeStep noise;
    noise.kind = RecipeStepKind::noise;
    GIANT_CHECK(!check_recipe_step(noise));
    noise.seed = 3000000000u;
    GIANT_CHECK(check_recipe_step(noise).has_value());
    noise.seed = 7;
    noise.name = std::string(200, 'n');
    GIANT_CHECK(check_recipe_step(noise).has_value());
}

GIANT_TEST("ground recipe: steps are alike by what their kind takes; a change is the steps between those alike") {
    RecipeStep a;
    a.kind = RecipeStepKind::raise;
    a.amount = 2.0f;
    RecipeStep b = a;
    b.height = 5.0f; // (not a raise's)
    b.wavelength = 1.0f;
    GIANT_CHECK(recipe_steps_alike(a, b) && a == b);
    b.name = "other";
    GIANT_CHECK(recipe_steps_alike(a, b) && !(a == b));
    b.amount = 3.0f;
    GIANT_CHECK(!recipe_steps_alike(a, b));
    // [a, t] against [a, mound, t]: the mound alone changed; its area is all that can differ.
    RecipeStep t;
    t.kind = RecipeStepKind::terrace;
    RecipeStep mound = a;
    mound.outline = {{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}};
    GroundRecipe before{{a, t}}, after{{a, mound, t}};
    const RecipeChange change = recipe_change(before, after);
    GIANT_CHECK(change.first == 1 && change.last == 1);
    const RecipeArea area = recipe_changed_area(before, after);
    GIANT_CHECK(!area.everywhere && area.x0 == 0.0 && area.x1 == 10.0);
    GIANT_CHECK(recipe_changed_area(after, before).x1 == 10.0);
    // [a, a] against [a]: one step gone, counted once.
    const RecipeChange gone = recipe_change(GroundRecipe{{a, a}}, GroundRecipe{{a}});
    GIANT_CHECK(gone.first + gone.last == 1 && recipe_changed_area(GroundRecipe{{a, a}}, GroundRecipe{{a}}).everywhere);
    after.steps[0].name = "named";
    GIANT_CHECK(recipe_changed_area(after, after).nowhere());
}

namespace {

// Ground falling 2% along x (40 m at x = 0, 20 m at x = 1000), with a 6 m hump at x = 300 and a
// 5 m dip at x = 600; the map is ramp()'s, given as `maps` for its first step.
GroundRecipe valley() {
    GroundRecipe r;
    RecipeStep slope;
    slope.kind = RecipeStepKind::import;
    slope.file = "ramp.pgm";
    slope.from = {0.0, -500.0};
    slope.to = {1000.0, 500.0};
    slope.low = 40.0f;
    slope.high = 20.0f;
    r.steps.push_back(slope);
    RecipeStep hump;
    hump.kind = RecipeStepKind::raise;
    hump.amount = 6.0f;
    hump.outline = square(270.0, -500.0, 330.0, 500.0);
    hump.falloff = 25.0f;
    r.steps.push_back(hump);
    RecipeStep dip = hump;
    dip.amount = -5.0f;
    dip.outline = square(570.0, -500.0, 630.0, 500.0);
    r.steps.push_back(dip);
    return r;
}

const HeightMap g_ramp = ramp();
const HeightMap* const g_valley_maps[] = {&g_ramp, nullptr, nullptr, nullptr};

RecipeStep river_step(std::vector<RecipePathPoint> path) {
    RecipeStep s;
    s.kind = RecipeStepKind::river;
    s.amount = 1.0f;
    s.falloff = 10.0f;
    s.path = std::move(path);
    return s;
}

} // namespace

GIANT_TEST("ground recipe: a river's water never runs uphill, cuts through a hump and pools in a dip") {
    GroundRecipe r = valley();
    const usize under = r.steps.size();
    r.steps.push_back(river_step({{50.0, 0.0, 8.0f}, {450.0, 0.0, 8.0f}, {950.0, 0.0, 8.0f}}));
    GIANT_CHECK(!check_recipe_step(r.steps.back()).has_value());
    const RecipePrepared p = prepare_recipe(r, g_valley_maps);
    const RecipeChannel& c = p.channels[under];
    GIANT_CHECK(c.samples.size() > 850 && c.samples.size() < 950);
    for (usize i = 1; i < c.samples.size(); ++i) {
        GIANT_CHECK(c.samples[i].level <= c.samples[i - 1].level);
        GIANT_CHECK(c.samples[i].bed < c.samples[i].level);
        GIANT_CHECK(c.samples[i].along > c.samples[i - 1].along);
    }
    // The ground under it is what the steps before leave.
    GroundRecipe before = r;
    before.steps.pop_back();
    GIANT_CHECK(near(c.samples[400].ground, recipe_height(before, g_valley_maps, c.samples[400].x, c.samples[400].z), 1e-3f));
    // Over the hump the channel is cut well under the ground beside it; at the dip the water stands
    // over the ground (a pool), with the ground under it left as it was.
    const float hump_ground = recipe_height(before, g_valley_maps, 300.0, 0.0);
    const float hump_bed = recipe_height(r, g_valley_maps, 300.0, 0.0);
    GIANT_CHECK(hump_bed < hump_ground - 3.0f);
    const auto sample_at = [&](double x) {
        usize best = 0;
        for (usize i = 0; i < c.samples.size(); ++i) {
            if (std::abs(c.samples[i].x - x) < std::abs(c.samples[best].x - x)) best = i;
        }
        return c.samples[best];
    };
    GIANT_CHECK(sample_at(600.0).level > sample_at(600.0).ground);
    bool pooled = false;
    for (double x = 590.0; x <= 620.0; x += 1.0) pooled = pooled || (sample_at(x).type == ChannelType::pool && sample_at(x).level > sample_at(x).ground);
    GIANT_CHECK(pooled);
    // Upstream of the hump the ground falls 2%: a plane bed; the water is the ground's less a little.
    GIANT_CHECK(sample_at(150.0).type == ChannelType::plane_bed);
    GIANT_CHECK(sample_at(150.0).level < sample_at(150.0).ground && sample_at(150.0).level > sample_at(150.0).ground - 1.0f);
    // Across: the middle deepest, its edge a little over the water, and past the falloff the ground as it was.
    const float middle = recipe_height(r, g_valley_maps, 150.0, 0.0);
    const float edge = recipe_height(r, g_valley_maps, 150.0, 3.9);
    GIANT_CHECK(middle < edge);
    GIANT_CHECK(near(recipe_height(r, g_valley_maps, 150.0, 30.0), recipe_height(before, g_valley_maps, 150.0, 30.0)));
    // The same every time, and prepared or not.
    GIANT_CHECK(near(recipe_height(r, g_valley_maps, 321.5, 1.25, 0.0f, &p), recipe_height(r, g_valley_maps, 321.5, 1.25)));
    // Its area: the spline's box and its reach.
    const RecipeArea a = recipe_step_area(r.steps.back());
    GIANT_CHECK(!a.everywhere && a.x0 <= 50.0 - 14.0 && a.x1 >= 950.0 + 14.0 && a.z0 <= -14.0 && a.z1 >= 14.0 && a.z1 < 40.0);
}

GIANT_TEST("ground recipe: a river's stretches are classed by their fall, steps and falls carved to match") {
    GIANT_CHECK(channel_type_of(0.0) == ChannelType::pool);
    GIANT_CHECK(channel_type_of(0.01) == ChannelType::pool_riffle);
    GIANT_CHECK(channel_type_of(0.02) == ChannelType::plane_bed);
    GIANT_CHECK(channel_type_of(0.05) == ChannelType::step_pool);
    GIANT_CHECK(channel_type_of(0.2) == ChannelType::cascade);
    GIANT_CHECK(channel_type_of(0.9) == ChannelType::falls);
    GIANT_CHECK(std::string(channel_type_name(ChannelType::step_pool)) == "step_pool");
    // A slope of 5% (step-pool) running into a 10 m cliff, then flat ground.
    GroundRecipe r;
    RecipeStep slope;
    slope.kind = RecipeStepKind::import;
    slope.file = "ramp.pgm";
    slope.from = {0.0, -100.0};
    slope.to = {200.0, 100.0};
    slope.low = 20.0f; // map black on the left: x = 0 lowest
    slope.high = 10.0f;
    r.steps.push_back(slope);
    RecipeStep cliff;
    cliff.kind = RecipeStepKind::flatten;
    cliff.height = 0.0f;
    cliff.outline = square(200.0, -100.0, 400.0, 100.0);
    r.steps.push_back(cliff);
    r.steps.push_back(river_step({{5.0, 0.0, 4.0f}, {395.0, 0.0, 4.0f}}));
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr, nullptr};
    const RecipePrepared p = prepare_recipe(r, maps);
    const RecipeChannel& c = p.channels[2];
    bool step_pool = false, falls = false;
    for (const RecipeChannel::Stretch& s : c.stretches) {
        step_pool = step_pool || s.type == ChannelType::step_pool;
        falls = falls || s.type == ChannelType::falls;
        GIANT_CHECK(s.to > s.from);
    }
    GIANT_CHECK(step_pool && falls);
    // The stretches cover the river once, in order.
    GIANT_CHECK(c.stretches.front().from == 0 && c.stretches.back().to == c.samples.size());
    for (usize k = 1; k < c.stretches.size(); ++k) GIANT_CHECK(c.stretches[k].from == c.stretches[k - 1].to);
    // In the step-pool stretch the bed holds level along each step and drops at its lip.
    usize level_runs = 0;
    for (const RecipeChannel::Stretch& s : c.stretches) {
        if (s.type != ChannelType::step_pool) continue;
        for (usize i = s.from + 1; i < s.to; ++i) level_runs += std::abs(c.samples[i].bed - c.samples[i - 1].bed) < 0.02f ? usize{1} : usize{0};
    }
    GIANT_CHECK(level_runs > 10);
    // Below the fall, a plunge pool deeper than the flat bed further on.
    usize foot = 0;
    for (const RecipeChannel::Stretch& s : c.stretches) {
        if (s.type == ChannelType::falls) foot = s.to;
    }
    GIANT_CHECK(foot > 0 && foot + 60 < c.samples.size());
    GIANT_CHECK(c.samples[foot + 1].bed < c.samples[foot + 50].bed - 0.5f);
}

GIANT_TEST("ground recipe: a path keeps a gentle level, cut into rises and built over dips, flat across") {
    GroundRecipe r = valley();
    RecipeStep path;
    path.kind = RecipeStepKind::path;
    path.amount = 0.05f;
    path.falloff = 6.0f;
    path.path = {{50.0, 10.0, 4.0f}, {950.0, 10.0, 4.0f}};
    r.steps.push_back(path);
    GIANT_CHECK(!check_recipe_step(path).has_value());
    const RecipePrepared p = prepare_recipe(r, g_valley_maps);
    const RecipeChannel& c = p.channels.back();
    for (usize i = 1; i < c.samples.size(); ++i) {
        const double run = c.samples[i].along - c.samples[i - 1].along;
        GIANT_CHECK(std::abs(c.samples[i].level - c.samples[i - 1].level) <= 0.05 * run + 1e-4);
    }
    GroundRecipe before = r;
    before.steps.pop_back();
    // Over the hump it is cut in, over the dip built up; across it is level but for its crown.
    GIANT_CHECK(recipe_height(r, g_valley_maps, 300.0, 10.0, 0.0f, &p) < recipe_height(before, g_valley_maps, 300.0, 10.0) - 1.0f);
    GIANT_CHECK(recipe_height(r, g_valley_maps, 600.0, 10.0, 0.0f, &p) > recipe_height(before, g_valley_maps, 600.0, 10.0) + 1.0f);
    GIANT_CHECK(std::abs(recipe_height(r, g_valley_maps, 150.0, 10.0, 0.0f, &p) - recipe_height(r, g_valley_maps, 150.0, 11.9, 0.0f, &p)) < 0.05f);
    GIANT_CHECK(near(recipe_height(r, g_valley_maps, 150.0, 20.5, 0.0f, &p), recipe_height(before, g_valley_maps, 150.0, 20.5)));
}

GIANT_TEST("ground recipe: rivers and paths are checked, saved, alike by their spline, and change all they read") {
    RecipeStep river = river_step({{0.0, 0.0, 6.0f}, {100.0, 0.0, 6.0f}});
    GIANT_CHECK(!check_recipe_step(river).has_value());
    RecipeStep bad = river;
    bad.path.resize(1);
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = river;
    bad.path[0].width = 0.1f;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = river;
    bad.outline = square(0, 0, 10, 10);
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = river;
    bad.amount = 0.0f;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    bad = river;
    bad.path[1] = {0.0, 0.5, 6.0f}; // under a metre long
    GIANT_CHECK(check_recipe_step(bad).has_value());
    RecipeStep raise;
    raise.path = river.path; // only rivers and paths take one
    GIANT_CHECK(check_recipe_step(raise).has_value());
    // Alike by spline and depth.
    RecipeStep moved = river;
    moved.path[1].z = 5.0;
    GIANT_CHECK(!recipe_steps_alike(river, moved));
    moved = river;
    moved.name = "beck";
    GIANT_CHECK(recipe_steps_alike(river, moved));
    // Saved.
    Scene scene;
    scene.recipe.steps = {river};
    RecipeStep path = river;
    path.kind = RecipeStepKind::path;
    path.amount = 0.1f;
    scene.recipe.steps.push_back(path);
    Scene loaded;
    GIANT_CHECK(!load_scene(save_scene(scene), loaded).has_value());
    GIANT_CHECK(loaded.recipe == scene.recipe);
    // A raise changed under one end of the river: the whole river's ground may move.
    GroundRecipe a, b;
    RecipeStep bump;
    bump.kind = RecipeStepKind::raise;
    bump.outline = square(0, -5, 10, 5);
    a.steps = {bump, river};
    b = a;
    b.steps[0].amount = 3.0f;
    const RecipeArea changed = recipe_changed_area(a, b);
    GIANT_CHECK(!changed.everywhere && changed.x1 >= 100.0);
    // A change far from it leaves it be.
    b = a;
    b.steps[0].outline = square(500, 500, 510, 510);
    a.steps[0].outline = square(500, 500, 510, 520);
    GIANT_CHECK(recipe_changed_area(a, b).x1 <= 510.0);
}

GIANT_TEST("ground recipe: a river's seed counts; a long diagonal river is cheap to look up; low banks are built up") {
    RecipeStep a = river_step({{0.0, 0.0, 6.0f}, {100.0, 0.0, 6.0f}});
    RecipeStep b = a;
    b.seed = 9;
    GIANT_CHECK(!recipe_steps_alike(a, b));
    RecipeStep pa = a, pb = b;
    pa.kind = pb.kind = RecipeStepKind::path;
    pa.amount = pb.amount = 0.1f;
    GIANT_CHECK(recipe_steps_alike(pa, pb)); // a path has no seed
    // 46 km on the diagonal, half a metre wide: its look-up holds a square per sample at most.
    GroundRecipe r;
    r.steps.push_back(river_step({{0.0, 0.0, 0.5f}, {32000.0, 32000.0, 0.5f}}));
    r.steps.back().falloff = 0.0f;
    GIANT_CHECK(!check_recipe_step(r.steps.back()).has_value());
    const RecipePrepared p = prepare_recipe(r, {});
    GIANT_CHECK(p.channels[0].squares.size() == p.channels[0].samples.size() && p.channels[0].samples.size() > 45000);
    // Flat ground at 10 m with its middle 2 m lower across a river running down a 1% slope:
    // where the ground beside it is lower than its edge, the bank is built up to the edge.
    GroundRecipe tilt;
    RecipeStep ground;
    ground.kind = RecipeStepKind::import;
    ground.file = "ramp.pgm";
    ground.from = {0.0, -100.0};
    ground.to = {400.0, 100.0};
    ground.low = 14.0f;
    ground.high = 10.0f;
    tilt.steps.push_back(ground);
    RecipeStep side;
    side.kind = RecipeStepKind::raise;
    side.amount = -3.0f;
    side.outline = square(0.0, 5.0, 400.0, 100.0); // the left bank low
    tilt.steps.push_back(side);
    RecipeStep river = river_step({{10.0, 0.0, 6.0f}, {390.0, 0.0, 6.0f}});
    river.falloff = 6.0f;
    tilt.steps.push_back(river);
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr, nullptr};
    const RecipePrepared tp = prepare_recipe(tilt, maps);
    const RecipeChannel& c = tp.channels[2];
    const float water = c.samples[200].level;
    GroundRecipe bare = tilt;
    bare.steps.pop_back();
    const double x = c.samples[200].x;
    GIANT_CHECK(recipe_height(bare, maps, x, 6.0) < water); // the low bank, under the water
    GIANT_CHECK(recipe_height(tilt, maps, x, 3.5, 0.0f, &tp) > water); // built up at the channel's edge
    GIANT_CHECK(near(recipe_height(tilt, maps, x, 20.0, 0.0f, &tp), recipe_height(bare, maps, x, 20.0)));
}

namespace {

// A recipe of one river step "beck" whose channel is the pool samples given, laid over `terrain`.
std::vector<Water> pool_water(const Terrain& terrain, std::vector<RecipeChannel::Sample> samples,
                              std::vector<std::string>& left_out) {
    GroundRecipe recipe;
    RecipeStep step;
    step.kind = RecipeStepKind::river;
    step.name = "beck";
    recipe.steps.push_back(step);
    RecipePrepared prepared;
    prepared.channels.resize(1);
    prepared.channels[0].samples = std::move(samples);
    return recipe_waters(recipe, prepared, terrain, {}, &left_out);
}

std::vector<RecipeChannel::Sample> pool_along_x(double x0, double x1, double z, float level0, float level1) {
    std::vector<RecipeChannel::Sample> out;
    for (double x = x0; x <= x1; x += 1.0) {
        RecipeChannel::Sample s;
        s.x = x;
        s.z = z;
        s.along = x - x0;
        s.width = 4.0f;
        const float t = static_cast<float>((x - x0) / (x1 - x0));
        s.level = level0 + (level1 - level0) * t;
        s.bed = s.level - 1.0f;
        s.ground = s.level + 0.4f;
        s.type = ChannelType::pool;
        s.pool = 1.0f;
        out.push_back(s);
    }
    return out;
}

} // namespace

GIANT_TEST("recipe water: a river drops and pools down its slope, under its banks, at any width and fall") {
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr};
    Terrain ground; // (only asked whether there is ground there)
    const Terrain::Heights flat(static_cast<usize>(ground.samples()) * ground.samples(), 0.0f);
    for (i32 x = -1; x <= 4; ++x) {
        for (i32 z = -2; z <= 1; ++z) ground.set({x, z}, flat);
    }
    for (const float slope : {0.002f, 0.005f, 0.012f, 0.02f, 0.035f, 0.05f, 0.07f, 0.1f, 0.15f, 0.25f, 0.45f}) {
        for (const float width : {1.0f, 2.0f, 4.0f, 9.0f, 25.0f, 60.0f}) {
            GroundRecipe r;
            RecipeStep hill;
            hill.kind = RecipeStepKind::import;
            hill.file = "ramp.pgm";
            hill.from = {0.0, -100.0};
            hill.to = {200.0, 100.0};
            hill.low = 200.0f * slope;
            hill.high = 0.0f;
            r.steps.push_back(hill);
            r.steps.push_back(river_step({{5.0, 0.0, width}, {195.0, 0.0, width}}));
            const RecipePrepared p = prepare_recipe(r, maps);
            const std::vector<RecipeChannel::Sample>& c = p.channels[1].samples;
            GIANT_CHECK(c.size() > 150);
            if (c.size() <= 150) continue;
            // What a run of water falling 35 % or more comes down in all: 1.5 m of it is a waterfall (WaterFalls), and
            // a river on an even slope less than that has none, only steps.
            const bool a_fall = slope >= 0.35f;
            float steep_run = 0.0f, steepest = 0.0f, tallest = 0.0f;
            const auto falls_by = [&](float drop, double run) {
                steep_run = static_cast<double>(drop) >= 0.35 * run ? steep_run + drop : 0.0f;
                tallest = std::max(tallest, steep_run);
                return drop / static_cast<float>(run);
            };
            usize still = 0, white = 0;
            for (usize i = 0; i < c.size(); ++i) {
                GIANT_CHECK(std::isfinite(c[i].level) && c[i].bed < c[i].level);
                GIANT_CHECK(c[i].level <= c[i].ground - 0.39f);        // never over the even water's banks
                GIANT_CHECK(c[i].level >= c[i].ground - 0.41f - 1.4f); // nor more than a step under it
                if (i == 0) continue;
                const float fall = falls_by(c[i - 1].level - c[i].level, c[i].along - c[i - 1].along);
                GIANT_CHECK(fall >= 0.0f && fall < 0.75f);
                steepest = std::max(steepest, fall);
                still += fall < 0.4f * slope ? usize{1} : usize{0};
                white += fall > 1.8f * slope ? usize{1} : usize{0};
            }
            GIANT_CHECK(near(c.front().level, c.front().ground - 0.4f, 1.0e-3f) && near(c.back().level, c.back().ground - 0.4f, 1.0e-3f));
            // (A plane bed runs even; so does what is too steep to stand between its steps. Drops under
            // 2 cm are left alone: a brook's riffles.)
            // (A wide river past a brook's riffles only swells over its steps: no white stairs from bank to bank.)
            const bool wide = width > 20.0f && slope > 0.034f;
            if ((slope == 0.012f && width >= 2.0f) || (slope > 0.034f && slope < 0.26f && !wide)) {
                GIANT_CHECK(still * 2 > c.size() && white > 10);
            }
            // (Over a step's lip it drops, no ramp: a steep brook's was one smooth chute.)
            if (slope > 0.09f && slope < 0.26f && !wide) GIANT_CHECK(steepest > 0.4f);
            if (slope == 0.05f && width > 8.0f) {
                // (The bed under a wide one lies as much more evenly: how far under the water it goes up and down.)
                float shallow = 1.0e9f, deep = 0.0f;
                for (usize i = c.size() / 4; i < c.size() * 3 / 4; ++i) {
                    const float even = c[i].ground - 0.4f - c[i].bed;
                    shallow = std::min(shallow, even);
                    deep = std::max(deep, even);
                }
                GIANT_CHECK(width > 20.0f ? deep - shallow < 0.9f : deep - shallow > 1.2f);
            }
            if (wide && slope < 0.26f) {
                GIANT_CHECK(steepest > 1.3f * slope);
                GIANT_CHECK(steepest < 0.7f * slope + 0.3f * 0.75f);
            }
            // The river drawn down it follows the steps: straight from point to point, never far off its level.
            std::vector<std::string> left_out;
            float off = 0.0f;
            for (const Water& w : recipe_waters(r, p, ground, {}, &left_out)) {
                if (w.kind != WaterKind::river) continue;
                GIANT_CHECK(w.path.size() <= k_max_water_points);
                steep_run = 0.0f;
                for (usize i = 1; i < w.path.size(); ++i) {
                    falls_by(w.path[i - 1].level - w.path[i].level, std::hypot(w.path[i].x - w.path[i - 1].x, w.path[i].z - w.path[i - 1].z));
                }
                usize k = 0;
                for (const RecipeChannel::Sample& at : c) {
                    while (k + 1 < w.path.size() && static_cast<double>(w.path[k + 1].x) < at.x) ++k;
                    if (k + 1 >= w.path.size() || static_cast<double>(w.path[k].x) > at.x) continue;
                    const double run = static_cast<double>(w.path[k + 1].x) - static_cast<double>(w.path[k].x);
                    const float t = run > 0.0 ? static_cast<float>((at.x - static_cast<double>(w.path[k].x)) / run) : 0.0f;
                    off = std::max(off, std::abs(w.path[k].level + (w.path[k + 1].level - w.path[k].level) * t - at.level));
                }
            }
            GIANT_CHECK(off < 0.11f);
            GIANT_CHECK(a_fall || tallest < 1.5f);
        }
    }
}

GIANT_TEST("ground recipe: a brook down a rough hillside steps without making falls the hill has not") {
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr, nullptr};
    usize stepped = 0;
    for (u32 seed = 1; seed <= 40; ++seed) {
        for (const float slope : {0.08f, 0.16f, 0.24f, 0.32f}) {
            GroundRecipe r;
            RecipeStep hill;
            hill.kind = RecipeStepKind::import;
            hill.file = "ramp.pgm";
            hill.from = {0.0, -100.0};
            hill.to = {400.0, 100.0};
            hill.low = 400.0f * slope;
            hill.high = 0.0f;
            r.steps.push_back(hill);
            RecipeStep rough;
            rough.kind = RecipeStepKind::noise;
            rough.amount = 1.0f + static_cast<float>(seed % 5);
            rough.wavelength = 15.0f + 10.0f * static_cast<float>(seed % 7);
            rough.octaves = 4;
            rough.seed = seed;
            r.steps.push_back(rough);
            r.steps.push_back(river_step({{5.0, 0.0, 1.0f + static_cast<float>(seed % 12)}, {395.0, 0.0, 3.0f}}));
            const RecipePrepared p = prepare_recipe(r, maps);
            const std::vector<RecipeChannel::Sample>& c = p.channels[2].samples;
            GIANT_CHECK(c.size() > 350);
            float steep = 0.0f;
            usize from = 0; // (where the run of steep water began)
            for (usize i = 1; i < c.size(); ++i) {
                const float run = static_cast<float>(c[i].along - c[i - 1].along), drop = c[i - 1].level - c[i].level;
                GIANT_CHECK(drop >= 0.0f && c[i].bed < c[i].level);
                if (drop < 0.35f * run) {
                    steep = 0.0f;
                    from = i;
                    continue;
                }
                steep += drop;
                // (A fall's worth of steep water, only where the ground itself comes down as far there.)
                const bool own = c[from].ground - c[i].ground >= 0.8f * steep;
                stepped += own ? usize{0} : usize{1};
                GIANT_CHECK(own || steep < 1.5f);
            }
        }
    }
    GIANT_CHECK(stepped > 1000);
}

GIANT_TEST("recipe water: a steep river too long for all its steps to be drawn gets no waterfalls instead") {
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr};
    Terrain ground; // (only asked whether there is ground there)
    const Terrain::Heights flat(static_cast<usize>(ground.samples()) * ground.samples(), 0.0f);
    const double tile = static_cast<double>(ground.samples() - 1) * ground.spacing();
    for (i32 x = -1; static_cast<double>(x) * tile < 8100.0; ++x) {
        for (i32 z = -1; z <= 0; ++z) ground.set({x, z}, flat);
    }
    for (const double length : {1000.0, 3000.0, 8000.0}) {
        for (const float slope : {0.1f, 0.2f, 0.25f, 0.3f, 0.33f}) {
            for (const float width : {1.0f, 3.0f, 8.0f}) {
                GroundRecipe r;
                RecipeStep hill;
                hill.kind = RecipeStepKind::import;
                hill.file = "ramp.pgm";
                hill.from = {0.0, -100.0};
                hill.to = {length, 100.0};
                hill.low = static_cast<float>(length) * slope;
                hill.high = 0.0f;
                r.steps.push_back(hill);
                r.steps.push_back(river_step({{5.0, 0.0, width}, {length - 5.0, 0.0, width}}));
                const RecipePrepared p = prepare_recipe(r, maps);
                std::vector<std::string> left_out;
                usize points = 0;
                double most = 0.0;
                for (const Water& w : recipe_waters(r, p, ground, {}, &left_out)) {
                    points += w.path.size();
                    GIANT_CHECK(w.path.size() <= k_max_water_points);
                    double steep = 0.0;
                    for (usize i = 1; i < w.path.size(); ++i) {
                        const double drop = static_cast<double>(w.path[i - 1].level) - static_cast<double>(w.path[i].level);
                        const double run = std::hypot(w.path[i].x - w.path[i - 1].x, w.path[i].z - w.path[i - 1].z);
                        GIANT_CHECK(drop >= 0.0);
                        steep = drop >= 0.35 * run ? steep + drop : 0.0;
                        most = std::max(most, steep);
                    }
                }
                GIANT_CHECK(points > 100 && most < 1.5);
            }
        }
    }
}

GIANT_TEST("ground recipe: a hill's own small falls stay whole among a brook's steps, no two of them alike") {
    // Terraces down a gentle slope, a ledge of 2.1 m every 47 m, wherever the steps would have come.
    HeightMap map;
    map.width = 401;
    map.height = 2;
    for (u32 z = 0; z < 2; ++z) {
        double level = 60.0;
        for (u32 x = 0; x < 401; ++x) {
            map.values.push_back(static_cast<float>(std::clamp(level / 60.0, 0.0, 1.0)));
            level -= x % 47 >= 40 && x % 47 < 43 ? 0.7 : 0.05;
        }
    }
    const HeightMap* maps[] = {&map, nullptr};
    std::vector<double> lengths;
    for (const float width : {1.0f, 2.0f, 4.0f, 7.0f}) {
        for (const double from : {2.0, 3.0, 5.5, 8.0, 11.0}) {
            GroundRecipe r;
            RecipeStep hill;
            hill.kind = RecipeStepKind::import;
            hill.file = "terraces.pgm";
            hill.from = {0.0, -100.0};
            hill.to = {400.0, 100.0};
            hill.low = 0.0f;
            hill.high = 60.0f;
            r.steps.push_back(hill);
            r.steps.push_back(river_step({{from, 0.0, width}, {398.0, 0.0, width}}));
            r.steps.back().amount = 0.2f; // (shallow: its bed stays under its water at every drop)
            const RecipePrepared p = prepare_recipe(r, maps);
            const std::vector<RecipeChannel::Sample>& c = p.channels[1].samples;
            usize falls = 0;
            double steep = 0.0, lip = -1.0;
            for (usize i = 1; i < c.size(); ++i) {
                GIANT_CHECK(c[i].bed < c[i].level - 0.05f);
                const double drop = static_cast<double>(c[i - 1].level) - static_cast<double>(c[i].level), run = c[i].along - c[i - 1].along;
                if (drop >= 0.35 * run) {
                    if (!(steep > 0.0)) {
                        if (lip >= 0.0) lengths.push_back(c[i - 1].along - lip);
                        lip = c[i - 1].along;
                    }
                    steep += drop;
                    continue;
                }
                if (steep >= 1.5) ++falls;
                steep = 0.0;
            }
            GIANT_CHECK(falls == 8);
        }
    }
    std::sort(lengths.begin(), lengths.end());
    GIANT_CHECK(lengths.size() > 200);
    if (lengths.size() > 200) GIANT_CHECK(lengths[lengths.size() * 9 / 10] > 1.4 * lengths[lengths.size() / 10]);
}

GIANT_TEST("ground recipe: a river's steps stay whole where its width changes, and shallow however wide it is") {
    const HeightMap map = ramp();
    const HeightMap* maps[] = {&map, nullptr};
    struct Case {
        float slope, first, last;
        double length;
    };
    for (const Case& t : {Case{0.012f, 5.0f, 10.0f, 1500.0}, Case{0.05f, 2.5f, 6.0f, 400.0}, Case{0.05f, 9.0f, 3.0f, 900.0},
                          Case{0.012f, 60.0f, 60.0f, 2000.0}, Case{0.0145f, 400.0f, 400.0f, 2000.0}, Case{0.1f, 3.0f, 30.0f, 500.0},
                          Case{0.05f, 6.0f, 24.0f, 100.0}}) {
        GroundRecipe r;
        RecipeStep hill;
        hill.kind = RecipeStepKind::import;
        hill.file = "ramp.pgm";
        hill.from = {0.0, -500.0};
        hill.to = {t.length, 500.0};
        hill.low = static_cast<float>(t.length) * t.slope;
        hill.high = 0.0f;
        r.steps.push_back(hill);
        r.steps.push_back(river_step({{5.0, 0.0, t.first}, {t.length - 5.0, 0.0, t.last}}));
        const RecipePrepared p = prepare_recipe(r, maps);
        const std::vector<RecipeChannel::Sample>& c = p.channels[1].samples;
        // In every quarter of it half the water stands (all but level), and it drops where its bed does.
        // (But where steps, not riffles, run out over a wide river: they die down there.)
        const bool steps = channel_type_of(static_cast<double>(t.slope)) != ChannelType::pool_riffle;
        for (usize quarter = 0; quarter < 4; ++quarter) {
            if (steps && c[(quarter + 1) * c.size() / 4 - 1].width > 10.0f) continue;
            usize still = 0, all = 0;
            for (usize i = std::max<usize>(1, quarter * c.size() / 4); i < (quarter + 1) * c.size() / 4; ++i) {
                still += c[i - 1].level - c[i].level < 0.4f * t.slope * static_cast<float>(c[i].along - c[i - 1].along) ? usize{1} : usize{0};
                ++all;
            }
            GIANT_CHECK(still * 2 > all);
        }
        for (usize i = 1; i < c.size(); ++i) {
            GIANT_CHECK(c[i].level <= c[i - 1].level && c[i].bed < c[i].level);
            GIANT_CHECK(c[i].level >= c[i].ground - 0.41f - 1.3f);
        }
        if (channel_type_of(static_cast<double>(t.slope)) == ChannelType::pool_riffle) {
            // (Shallow where the water runs down a riffle, deep in the pools between.)
            double run_depth = 0.0, pool_depth = 0.0;
            usize runs = 0, pools = 0;
            for (usize i = 1; i < c.size(); ++i) {
                const bool falling = c[i - 1].level - c[i].level > 1.5f * t.slope * static_cast<float>(c[i].along - c[i - 1].along);
                (falling ? run_depth : pool_depth) += static_cast<double>(c[i].level - c[i].bed);
                (falling ? runs : pools) += 1;
            }
            GIANT_CHECK(runs > 10 && pools > 10);
            GIANT_CHECK(run_depth / static_cast<double>(runs) + 0.2 < pool_depth / static_cast<double>(pools));
        }
        if (channel_type_of(static_cast<double>(t.slope)) != ChannelType::step_pool) continue;
        usize drops = 0, with_bed = 0;
        for (usize i = 4; i + 4 < c.size(); ++i) {
            // (A drop's first sample: level before it, falling after. The bed falls there too.)
            if (!(c[i - 1].level - c[i].level < 0.02f && c[i].level - c[i + 1].level > 0.1f)) continue;
            ++drops;
            with_bed += c[i - 2].bed - c[i + 2].bed > 0.15f ? usize{1} : usize{0};
        }
        // (The short one: only that its water never rises as it widens.)
        if (t.length < 300.0) continue;
        GIANT_CHECK(drops > 10 && with_bed * 10 > drops * 9);
    }
}

GIANT_TEST("recipe water: a pool's lake stands at its lowest level, not over its banks") {
    // A bowl over one 64 m tile: flat at 0 within 15 m of (32, 32), rising a metre a metre past that.
    Terrain t;
    const u32 n = t.samples();
    Terrain::Heights h(static_cast<usize>(n) * n);
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const double x = i * t.spacing() - 32.0, z = j * t.spacing() - 32.0;
            h[static_cast<usize>(j) * n + i] = static_cast<float>(std::max(0.0, std::sqrt(x * x + z * z) - 15.0));
        }
    }
    t.set({0, 0}, h);
    std::vector<std::string> left_out;
    const std::vector<Water> w = pool_water(t, pool_along_x(20.0, 44.0, 32.0, 1.5f, 0.5f), left_out);
    GIANT_CHECK(left_out.empty());
    GIANT_CHECK(w.size() == 1);
    if (w.size() != 1) return;
    GIANT_CHECK(w[0].kind == WaterKind::lake && w[0].name == "beck pool 1");
    GIANT_CHECK(w[0].level == 0.5f);
    for (const WaterPoint& p : w[0].outline) GIANT_CHECK(std::sqrt((p.x - 32) * (p.x - 32) + (p.z - 32) * (p.z - 32)) < 16.5);
}

GIANT_TEST("recipe water: a river runs on into the lakes either side of it, no dry strip where they meet") {
    // The bowl of the test before (flat at 0 within 15 m of (32, 32)); a river running down to it along
    // z = 32, a pool across it (x 20 to 44, its lake at 0.5 m) and the river running on below. The lake
    // is walled off from the channel either side of the pool, so the river must reach over that.
    Terrain t;
    const u32 n = t.samples();
    Terrain::Heights h(static_cast<usize>(n) * n);
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const double x = i * t.spacing() - 32.0, z = j * t.spacing() - 32.0;
            h[static_cast<usize>(j) * n + i] = static_cast<float>(std::max(0.0, std::sqrt(x * x + z * z) - 15.0));
        }
    }
    t.set({0, 0}, h);
    std::vector<RecipeChannel::Sample> s;
    for (double x = 2.0; x <= 62.0; x += 1.0) {
        RecipeChannel::Sample c;
        c.x = x;
        c.z = 32.0;
        c.along = x - 2.0;
        c.width = 4.0f;
        const bool pool = x >= 20.0 && x <= 44.0;
        c.level = x < 20.0 ? 1.5f + 0.05f * static_cast<float>(20.0 - x)
                           : (pool ? 1.5f - static_cast<float>(x - 20.0) / 24.0f : 0.5f - 0.1f * static_cast<float>(x - 44.0));
        c.bed = c.level - 1.0f;
        c.ground = c.level + 0.4f;
        c.type = pool ? ChannelType::pool : ChannelType::plane_bed;
        c.pool = pool ? 1.0f : 0.0f;
        s.push_back(c);
    }
    std::vector<std::string> left_out;
    const std::vector<Water> w = pool_water(t, s, left_out);
    GIANT_CHECK(left_out.empty());
    usize lakes = 0, rivers = 0;
    for (const Water& b : w) (b.kind == WaterKind::lake ? lakes : rivers) += 1;
    GIANT_CHECK(lakes == 1 && rivers == 2);
    // Water all along its middle and either side of it, from its first sample to its last, and right
    // across the water's width where the river meets the lake (no dry notch beside it).
    for (double x = 2.0; x <= 62.0; x += 0.25) {
        for (const double z : {31.0, 32.0, 33.0}) GIANT_CHECK(water_at(w, x, z));
    }
    for (const double x0 : {20.0, 44.0}) {
        for (double x = x0 - 1.0; x <= x0 + 1.0; x += 0.25) {
            for (double z = 30.25; z <= 33.75; z += 0.25) GIANT_CHECK(water_at(w, x, z));
        }
    }
    // The rivers reach into the pool until clear of its walls (pool_lake's: half the width and a sample
    // round the samples outside the pool, at x 19 and 45) by two samples more, and no further; the one
    // below meets the lake at its level (the pool's last, 0.5 m), with the lake's waves.
    const double clear = 2.0 + 3.0 * t.spacing();
    for (const Water& b : w) {
        if (b.kind != WaterKind::river) continue;
        GIANT_CHECK(b.waves == 0.5f);
        if (b.path.front().x < 20.0) {
            GIANT_CHECK(b.path.back().x - 19.0 > clear && b.path.back().x - 1.0 - 19.0 <= clear);
            // Into the pool below, falling to the lake's level at its end, as wide as the walls reach.
            GIANT_CHECK(b.path.back().level == 0.5f && b.path.back().width >= 4.0f + 6.0f * static_cast<float>(t.spacing()));
            for (const RiverPoint& p : b.path) GIANT_CHECK(p.x <= 20.0 || (p.level <= 1.5f && p.level >= 0.5f));
        }
        if (b.path.back().x > 44.0) {
            GIANT_CHECK(45.0 - b.path.front().x > clear && 45.0 - b.path.front().x - 1.0 <= clear);
            for (const RiverPoint& p : b.path) {
                if (p.x < 44.0) GIANT_CHECK(p.level == 0.5f && p.width >= 4.0f + 6.0f * static_cast<float>(t.spacing()));
                if (p.x == 44.0) GIANT_CHECK(p.level == 0.5f);
            }
        }
    }
    // Its flow is the running stretches' own (to the pool's first and last samples): the same however
    // deep the pool's bed lies inside them.
    std::vector<RecipeChannel::Sample> deep = s;
    for (RecipeChannel::Sample& c : deep) {
        if (c.type == ChannelType::pool && c.x > 20.0 && c.x < 44.0) c.bed = c.level - 3.0f;
    }
    const std::vector<Water> w2 = pool_water(t, deep, left_out);
    GIANT_CHECK(left_out.empty() && w2.size() == w.size());
    for (usize k = 0; k < w.size() && k < w2.size(); ++k) {
        if (w[k].kind == WaterKind::river) GIANT_CHECK(w2[k].flow == w[k].flow);
    }
}

GIANT_TEST("recipe water: where a river runs level with a lake, the lake spreads round it, no dry ring beside it") {
    // The bowl of the tests before (flat at 0 within 15 m of (32, 32)), a pool across it (x 20 to 40,
    // its lake at 0.5 m) and the river below it running level with the lake to x 47, then falling.
    Terrain t;
    const u32 n = t.samples();
    Terrain::Heights h(static_cast<usize>(n) * n);
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const double x = i * t.spacing() - 32.0, z = j * t.spacing() - 32.0;
            h[static_cast<usize>(j) * n + i] = static_cast<float>(std::max(0.0, std::sqrt(x * x + z * z) - 15.0));
        }
    }
    t.set({0, 0}, h);
    std::vector<RecipeChannel::Sample> s;
    for (double x = 2.0; x <= 62.0; x += 1.0) {
        RecipeChannel::Sample c;
        c.x = x;
        c.z = 32.0;
        c.along = x - 2.0;
        c.width = 4.0f;
        const bool pool = x >= 20.0 && x <= 40.0;
        c.level = x < 20.0 ? 1.5f + 0.05f * static_cast<float>(20.0 - x)
                           : (pool ? 1.5f - static_cast<float>(x - 20.0) / 20.0f
                                   : (x <= 47.0 ? 0.5f : 0.5f - 0.1f * static_cast<float>(x - 47.0)));
        c.bed = c.level - 1.0f;
        c.ground = c.level + 0.4f;
        c.type = pool ? ChannelType::pool : ChannelType::plane_bed;
        c.pool = pool ? 1.0f : 0.0f;
        s.push_back(c);
    }
    std::vector<std::string> left_out;
    const std::vector<Water> w = pool_water(t, s, left_out);
    GIANT_CHECK(left_out.empty());
    // Beside the level stretch (its water 1.75 m either side of its middle there), water at the lake's
    // level (the lake, or the river laid as wide as the walls reach): where a wall round it would have
    // cut the lake off, half the width and a sample from the river's middle.
    for (double x = 41.0; x <= 46.0; x += 0.5) {
        for (const double z : {29.25, 29.75, 34.25, 34.75}) {
            const auto here = water_at(w, x, z);
            GIANT_CHECK(here && here->level == 0.5f);
        }
    }
    // The river laid as wide as the walls reach along the level stretch (the walls' disks: half the width
    // and a sample, the river's half width and three), as wide as its water where it falls away.
    const float wide = 4.0f + 6.0f * static_cast<float>(t.spacing());
    usize level_points = 0;
    for (const Water& b : w) {
        if (b.kind != WaterKind::river || b.path.front().x < 30.0) continue;
        for (const RiverPoint& p : b.path) {
            if (p.x >= 40.0 && p.x <= 47.0) {
                GIANT_CHECK(p.width >= wide && p.level == 0.5f);
                ++level_points;
            }
            if (p.x >= 48.0) GIANT_CHECK(p.width < 4.0f);
        }
    }
    GIANT_CHECK(level_points >= 2);
}

GIANT_TEST("recipe water: a river reaches no further into a pool whose lake could not be made, nor widens there") {
    // Flat ground at 0: the pool's water at 1 m spreads to the edge, so its lake is left out.
    Terrain t;
    t.set({0, 0}, Terrain::Heights(static_cast<usize>(t.samples()) * t.samples(), 0.0f));
    std::vector<RecipeChannel::Sample> s;
    for (double x = 2.0; x <= 62.0; x += 1.0) {
        RecipeChannel::Sample c;
        c.x = x;
        c.z = 32.0;
        c.along = x - 2.0;
        c.width = 4.0f;
        const bool pool = x >= 20.0 && x <= 44.0;
        c.level = x < 20.0 ? 1.0f + 0.1f * static_cast<float>(20.0 - x) : (pool ? 1.0f : 1.0f - 0.1f * static_cast<float>(x - 44.0));
        c.bed = c.level - 1.0f;
        c.ground = c.level + 0.4f;
        c.type = pool ? ChannelType::pool : ChannelType::plane_bed;
        c.pool = pool ? 1.0f : 0.0f;
        s.push_back(c);
    }
    std::vector<std::string> left_out;
    const std::vector<Water> w = pool_water(t, s, left_out);
    GIANT_CHECK(left_out.size() == 1 && left_out[0].find("beck pool 1: its basin does not close") == 0);
    GIANT_CHECK(w.size() == 2);
    for (const Water& b : w) {
        GIANT_CHECK(b.kind == WaterKind::river);
        // To the pool's first and last samples, as before, as wide as its water.
        if (b.path.front().x < 20.0) GIANT_CHECK(b.path.back().x == 20.0);
        if (b.path.back().x > 44.0) GIANT_CHECK(b.path.front().x == 44.0);
        for (const RiverPoint& p : b.path) GIANT_CHECK(p.width < 4.0f);
    }
}

GIANT_TEST("recipe water: a pool whose water would reach missing ground or a shallow one is left out, with why") {
    // Flat ground at 0 over one tile: water at 1 m spreads to its edge.
    Terrain t;
    t.set({0, 0}, Terrain::Heights(static_cast<usize>(t.samples()) * t.samples(), 0.0f));
    std::vector<std::string> left_out;
    GIANT_CHECK(pool_water(t, pool_along_x(20.0, 44.0, 32.0, 1.0f, 1.0f), left_out).empty());
    GIANT_CHECK(left_out.size() == 1 && left_out[0].find("beck pool 1: its basin does not close") == 0);
    left_out.clear();
    GIANT_CHECK(pool_water(t, pool_along_x(20.0, 44.0, 32.0, 0.1f, 0.1f), left_out).empty());
    GIANT_CHECK(left_out.size() == 1 && left_out[0] == "beck pool 1: too shallow for a lake");
}

namespace {

// Rolling hills (noise 20 m either side, 120 m across) and rain over [0, 160] squared.
GroundRecipe rained_hills(float drops = 1.0f, u32 seed = 7) {
    GroundRecipe recipe;
    RecipeStep hills;
    hills.kind = RecipeStepKind::noise;
    hills.amount = 20.0f;
    hills.wavelength = 120.0f;
    hills.octaves = 3;
    recipe.steps.push_back(hills);
    RecipeStep rain;
    rain.kind = RecipeStepKind::erode;
    rain.amount = drops;
    rain.seed = seed;
    rain.falloff = 8.0f;
    rain.outline = {{0, 0}, {160, 0}, {160, 160}, {0, 160}};
    recipe.steps.push_back(rain);
    return recipe;
}

} // namespace

GIANT_TEST("ground recipe: rain wears gullies into slopes and lays soil below, inside its outline only") {
    const GroundRecipe recipe = rained_hills();
    GroundRecipe dry = recipe;
    dry.steps.pop_back();
    const RecipePrepared prepared = prepare_recipe(recipe, {});
    const RecipeChannel& worn = prepared.channels[1];
    GIANT_CHECK(!worn.empty() && worn.samples.empty() && worn.change.width >= 161 && worn.change.height >= 161);
    double cut = 0.0, laid = 0.0, deepest = 0.0, cut_height = 0.0, laid_height = 0.0;
    for (double z = 0.0; z <= 160.0; z += 1.0) {
        for (double x = 0.0; x <= 160.0; x += 1.0) {
            const double d = static_cast<double>(recipe_height(recipe, {}, x, z, 0.0f, &prepared)) -
                             static_cast<double>(recipe_height(dry, {}, x, z));
            const double under = static_cast<double>(recipe_height(dry, {}, x, z));
            if (d < 0.0) cut -= d, cut_height -= d * under;
            if (d > 0.0) laid += d, laid_height += d * under;
            deepest = std::max(deepest, -d);
        }
    }
    // It wears the ground: gullies tens of centimetres deep, soil laid down, never more laid than cut.
    GIANT_CHECK(deepest > 0.2 && deepest < 20.0);
    GIANT_CHECK(cut > 50.0 && laid > 0.5 * cut && laid <= cut * 1.001);
    // Soil is laid lower down than it was taken from.
    GIANT_CHECK(laid_height / laid < cut_height / cut - 1.0);
    // Outside its outline the ground is the hills'.
    for (const auto& [x, z] : {std::pair{-10.0, 80.0}, std::pair{170.0, 80.0}, std::pair{80.0, -5.0}, std::pair{80.0, 300.0}}) {
        GIANT_CHECK(recipe_height(recipe, {}, x, z, 0.0f, &prepared) == recipe_height(dry, {}, x, z));
    }
    // The same drops every time; another seed, other drops; more rain, more worn.
    const RecipePrepared again = prepare_recipe(recipe, {});
    GIANT_CHECK(again.channels[1].change.metres == worn.change.metres);
    GIANT_CHECK(prepare_recipe(rained_hills(1.0f, 8), {}).channels[1].change.metres != worn.change.metres);
    double more = 0.0;
    const RecipePrepared wetter = prepare_recipe(rained_hills(3.0f), {});
    for (const float m : wetter.channels[1].change.metres) more += m < 0.0f ? -static_cast<double>(m) : 0.0;
    GIANT_CHECK(more > cut * 1.5);
    // Without its worked-out grid, the step leaves the ground alone.
    GIANT_CHECK(recipe_step_height(recipe.steps[1], nullptr, 80.0, 80.0, 3.0f) == 3.0f);
}

GIANT_TEST("ground recipe: erode steps are checked, saved, alike by their rain, and change all they read") {
    GroundRecipe recipe = rained_hills();
    GIANT_CHECK(!check_recipe_step(recipe.steps[1]).has_value());
    RecipeStep bad = recipe.steps[1];
    bad.outline.clear();
    GIANT_CHECK(check_recipe_step(bad).has_value()); // rain falls inside an outline
    bad = recipe.steps[1];
    bad.outline = {{0, 0}, {1100, 0}, {0, 100}};
    GIANT_CHECK(check_recipe_step(bad).has_value()); // over 1024 m across
    bad = recipe.steps[1];
    bad.amount = 5.0f;
    GIANT_CHECK(check_recipe_step(bad).has_value());
    // Saved and read back the same.
    GroundRecipe loaded;
    GIANT_CHECK(!load_ground_recipe(save_ground_recipe(recipe), loaded).has_value());
    GIANT_CHECK(loaded == recipe);
    // Alike by amount and seed; a name does not count.
    RecipeStep other = recipe.steps[1];
    other.name = "wet";
    GIANT_CHECK(recipe_steps_alike(other, recipe.steps[1]));
    other.seed = 9;
    GIANT_CHECK(!recipe_steps_alike(other, recipe.steps[1]));
    // A change to the hills under part of it moves all it reads (it is the same step in both).
    GroundRecipe changed = recipe;
    RecipeStep bump;
    bump.kind = RecipeStepKind::raise;
    bump.amount = 2.0f;
    bump.outline = {{10, 10}, {20, 10}, {20, 20}, {10, 20}};
    changed.steps.insert(changed.steps.begin() + 1, bump);
    const RecipeArea area = recipe_changed_area(recipe, changed);
    GIANT_CHECK(!area.everywhere && area.x0 <= 0.0 && area.x1 >= 160.0 && area.z0 <= 0.0 && area.z1 >= 160.0);
    // A change just past its outline, where its drops still run, moves all of it too.
    GroundRecipe beside = recipe;
    bump.outline = {{162, 10}, {164, 10}, {164, 20}, {162, 20}};
    beside.steps.insert(beside.steps.begin() + 1, bump);
    const RecipeArea ring = recipe_changed_area(recipe, beside);
    GIANT_CHECK(!ring.everywhere && ring.x0 <= 0.0 && ring.z0 <= 0.0);
    const RecipeArea reads = recipe_step_reads(recipe.steps[1]);
    GIANT_CHECK(reads.x0 < 0.0 && reads.x1 > 160.0 && reads.z1 > 160.0);
    // Its cost: the grid it reads and its drops' steps.
    GIANT_CHECK(recipe_step_samples(recipe.steps[1]) >= 161 * 161);
    GIANT_CHECK(recipe_step_rain(recipe.steps[1]) >= 161 * 161 * 64);
}

GIANT_TEST("ground recipe: rain wears the same ground on every machine") {
    // Fixed numbers (as the noise's are): a compiler or processor that worked the drops out
    // otherwise would make other ground from the same recipe.
    const RecipePrepared p = prepare_recipe(rained_hills(), {});
    const RecipeChannel::Change& c = p.channels[1].change;
    GIANT_CHECK(c.width == 169 && c.height == 169);
    double sum = 0.0, abs_sum = 0.0;
    for (const float v : c.metres) sum += static_cast<double>(v), abs_sum += std::abs(static_cast<double>(v));
    GIANT_CHECK_NEAR(sum, 0.0, 1.0e-2); // (no soil lost: what a drop carries off the grid stays at its edge)
    GIANT_CHECK_NEAR(abs_sum, 12786.142773, 1.0e-2);
    GIANT_CHECK_NEAR(static_cast<double>(c.metres[5000]), 1.718897, 1.0e-4);
    GIANT_CHECK_NEAR(static_cast<double>(c.metres[12345]), -0.028978, 1.0e-4);
    GIANT_CHECK_NEAR(static_cast<double>(c.metres[20000]), -0.205544, 1.0e-4);
}

GIANT_TEST("ground recipe: rain leaves gullies, not a slope pitted all over") {
    // What the rain did, against the mean of its four neighbours a metre off: a gully is metres
    // wide and smooth across a sample; lone drops' pits and mounds are not (0.13 m when drops
    // kept a twentieth of their way and what they did was not smoothed: a steep slope bumpy all
    // over from afar, the owner's PC 2026-12-18).
    const RecipePrepared p = prepare_recipe(rained_hills(), {});
    const RecipeChannel::Change& c = p.channels[1].change;
    const auto m = [&](u32 i, u32 j) { return static_cast<double>(c.metres[static_cast<usize>(j) * c.width + i]); };
    double rough = 0.0, deepest = 0.0;
    usize n = 0;
    for (u32 j = 20; j + 20 < c.height; ++j) {
        for (u32 i = 20; i + 20 < c.width; ++i, ++n) {
            const double lone = m(i, j) - 0.25 * (m(i - 1, j) + m(i + 1, j) + m(i, j - 1) + m(i, j + 1));
            rough += lone * lone;
            deepest = std::max(deepest, -m(i, j));
        }
    }
    GIANT_CHECK(std::sqrt(rough / static_cast<double>(n)) < 0.03);
    GIANT_CHECK(deepest > 0.5); // (the gullies are still there)
    // The most rain: no trench where the drops leave the grid (their soil stays at its edge;
    // carried off, the edge was cut 14 m deep here, hills 31 m from foot to top), and no soil made.
    const RecipePrepared heavy = prepare_recipe(rained_hills(4.0f), {});
    double trench = 0.0, sum = 0.0;
    for (const float v : heavy.channels[1].change.metres) trench = std::max(trench, -static_cast<double>(v)), sum += static_cast<double>(v);
    GIANT_CHECK(trench > 1.0 && trench < 6.0);
    GIANT_CHECK(std::abs(sum) < 1.0);
}

GIANT_TEST("ground recipe: a channel is near only where it can move the ground; channels worked out alike shape alike") {
    GroundRecipe r;
    RecipeStep trail = river_step({{0.0, 0.0, 4.0f}, {60.0, 20.0, 4.0f}, {120.0, -30.0, 9.0f}, {125.0, -30.0, 9.0f}});
    trail.kind = RecipeStepKind::path;
    trail.amount = 0.1f;
    trail.surface = PathSurface::trail;
    trail.dip = 0.5f;
    trail.falloff = 6.0f;
    RecipeStep river = river_step({{-40.0, -50.0, 6.0f}, {30.0, 40.0, 6.0f}, {90.0, 45.0, 6.0f}});
    r.steps = {trail, river};
    const RecipePrepared p = prepare_recipe(r, {});
    // Against every stretch tried in turn, below zero too (the squares' keys sort as their
    // places do), on a grid finer than the squares.
    usize within_count = 0, moved = 0;
    for (usize k = 0; k < 2; ++k) {
        const RecipeChannel& c = p.channels[k];
        for (double z = -90.0; z <= 90.0; z += 0.7) {
            for (double x = -80.0; x <= 160.0; x += 0.7) {
                bool by_hand = false;
                for (usize a = 0; a + 1 < c.samples.size() && !by_hand; ++a) {
                    const double ex = c.samples[a + 1].x - c.samples[a].x, ez = c.samples[a + 1].z - c.samples[a].z;
                    const double length = ex * ex + ez * ez;
                    const double t = length > 0.0 ? std::clamp(((x - c.samples[a].x) * ex + (z - c.samples[a].z) * ez) / length, 0.0, 1.0) : 0.0;
                    const double dx = x - (c.samples[a].x + t * ex), dz = z - (c.samples[a].z + t * ez);
                    by_hand = dx * dx + dz * dz <= c.reach * c.reach;
                }
                const float h = 3.0f + static_cast<float>(std::sin(x * 0.1) * 2.0);
                const bool within = recipe_channel_near(c, x, z);
                const bool changed = recipe_step_height(r.steps[k], nullptr, x, z, h, &c) != h;
                GIANT_CHECK(within == by_hand);
                GIANT_CHECK(by_hand || !changed);
                within_count += within ? 1 : 0;
                moved += changed ? 1 : 0;
            }
        }
    }
    // (Near is not much more than where it moves: the corridor, not the box.)
    GIANT_CHECK(moved > 2000 && within_count < moved * 2);
    GIANT_CHECK(!recipe_channel_near(RecipeChannel{}, 0.0, 0.0));
    // The same steps over the same ground: the same channels; the trail's ground raised under
    // one end: not the same.
    const RecipePrepared again = prepare_recipe(r, {});
    GIANT_CHECK(p.channels[0].shapes_as(again.channels[0]) && p.channels[1].shapes_as(again.channels[1]));
    GroundRecipe raised = r;
    RecipeStep mound;
    mound.kind = RecipeStepKind::raise;
    mound.amount = 2.0f;
    mound.outline = {{100.0, -50.0}, {140.0, -50.0}, {140.0, -10.0}, {100.0, -10.0}};
    raised.steps.insert(raised.steps.begin(), mound);
    const RecipePrepared other = prepare_recipe(raised, {});
    GIANT_CHECK(!p.channels[0].shapes_as(other.channels[1]));
    GIANT_CHECK(p.channels[1].shapes_as(other.channels[2])); // (the river is nowhere near the mound)
}
