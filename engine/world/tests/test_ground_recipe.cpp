// The ground recipe: steps that make the ground from height maps, their areas and fades.
#include "giant/world/ground_recipe.h"
#include "giant/world/scene.h"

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
    for (const char* name : {"import", "stamp", "noise", "terrace", "raise", "flatten"}) {
        const auto kind = recipe_step_kind_of(name);
        GIANT_CHECK(kind.has_value() && std::string(recipe_step_kind_name(*kind)) == name);
    }
    GIANT_CHECK(!recipe_step_kind_of("erode").has_value());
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
