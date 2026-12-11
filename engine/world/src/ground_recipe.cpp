#include "giant/world/ground_recipe.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

// The same heights on every machine: no fused multiply-adds here (CMake sets -ffp-contract=off
// for this file on the other compilers).
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#endif

namespace giant::world {

namespace {

constexpr const char* k_kind_names[] = {"import", "stamp", "noise", "terrace", "raise", "flatten"};

bool takes_map(RecipeStepKind kind) { return kind == RecipeStepKind::import || kind == RecipeStepKind::stamp; }

bool finite(double v) { return std::isfinite(v); }

// How far inside a polygon a place lies (metres to its nearest edge), negative outside.
double inside_outline(std::span<const GroundPoint> outline, double x, double z) {
    bool in = false;
    double nearest = std::numeric_limits<double>::max();
    for (usize i = 0, j = outline.size() - 1; i < outline.size(); j = i++) {
        const GroundPoint& a = outline[j];
        const GroundPoint& b = outline[i];
        if ((a.z > z) != (b.z > z) && x < (b.x - a.x) * (z - a.z) / (b.z - a.z) + a.x) {
            in = !in;
        }
        const double ex = b.x - a.x, ez = b.z - a.z;
        const double length = ex * ex + ez * ez;
        const double t = length > 0.0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / length, 0.0, 1.0) : 0.0;
        const double dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
        nearest = std::min(nearest, dx * dx + dz * dz);
    }
    const double d = std::sqrt(nearest);
    return in ? d : -d;
}

// How far inside the step's rectangle a place lies, negative outside.
double inside_rectangle(const RecipeStep& step, double x, double z) {
    const double x0 = std::min(step.from.x, step.to.x), x1 = std::max(step.from.x, step.to.x);
    const double z0 = std::min(step.from.z, step.to.z), z1 = std::max(step.from.z, step.to.z);
    return std::min(std::min(x - x0, x1 - x), std::min(z - z0, z1 - z));
}

u32 mix(u32 a, u32 b, u32 seed) {
    u32 h = a * 0x9E3779B1u ^ (b * 0x85EBCA77u + seed * 0xC2B2AE3Du);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

// A lattice point's value, -1 to 1.
double lattice(i64 i, i64 j, u32 seed) {
    return static_cast<double>(mix(static_cast<u32>(i), static_cast<u32>(j), seed) >> 8) * (2.0 / 16777215.0) - 1.0;
}

} // namespace

const char* recipe_step_kind_name(RecipeStepKind kind) { return k_kind_names[static_cast<usize>(kind)]; }

std::optional<RecipeStepKind> recipe_step_kind_of(std::string_view name) {
    for (usize i = 0; i < std::size(k_kind_names); ++i) {
        if (name == k_kind_names[i]) return static_cast<RecipeStepKind>(i);
    }
    return std::nullopt;
}

std::optional<std::string> check_recipe_step(const RecipeStep& step) {
    if (static_cast<usize>(step.kind) >= std::size(k_kind_names)) return "kind is not a step's";
    if (step.name.size() > k_max_recipe_name) return "name must be at most " + std::to_string(k_max_recipe_name) + " bytes";
    if (step.seed > k_max_recipe_seed) return "seed must be 0 to " + std::to_string(k_max_recipe_seed);
    if (!(step.strength >= 0.0f && step.strength <= 1.0f)) return "strength must be 0 to 1";
    if (!(step.falloff >= 0.0f && step.falloff <= k_max_recipe_falloff)) {
        return "falloff must be 0 to " + std::to_string(static_cast<int>(k_max_recipe_falloff)) + " metres";
    }
    if (!step.outline.empty() && (step.outline.size() < 3 || step.outline.size() > k_max_recipe_outline)) {
        return "outline must be 3 to " + std::to_string(k_max_recipe_outline) + " points (or none)";
    }
    for (const GroundPoint& p : step.outline) {
        if (!finite(p.x) || !finite(p.z) || std::abs(p.x) > 1.0e7 || std::abs(p.z) > 1.0e7) {
            return "outline points must be within 10000 km of the origin";
        }
    }
    const auto height_ok = [](float v) { return std::isfinite(v) && std::abs(v) <= 10000.0f; };
    if (takes_map(step.kind)) {
        if (step.file.empty() || step.file.size() > 1024) return "file must be 1 to 1024 characters";
        for (const double v : {step.from.x, step.from.z, step.to.x, step.to.z}) {
            if (!finite(v) || std::abs(v) > 1.0e7) return "from and to must be within 10000 km of the origin";
        }
        if (step.from.x == step.to.x || step.from.z == step.to.z) return "from and to must differ on x and on z";
        if (!height_ok(step.low) || !height_ok(step.high)) return "low and high must be within 10000 metres";
    }
    if (!height_ok(step.amount)) return "amount must be within 10000 metres";
    if (!height_ok(step.height)) return "height must be within 10000 metres";
    if (step.kind == RecipeStepKind::noise) {
        if (!(step.wavelength >= 0.5f && step.wavelength <= k_max_recipe_wavelength)) {
            return "wavelength must be 0.5 to " + std::to_string(static_cast<int>(k_max_recipe_wavelength)) + " metres";
        }
        if (step.octaves < 1 || step.octaves > k_max_recipe_octaves) {
            return "octaves must be 1 to " + std::to_string(k_max_recipe_octaves);
        }
    }
    if (step.kind == RecipeStepKind::terrace) {
        if (!(step.amount >= 0.05f)) return "a terrace's amount (its step's height) must be 0.05 metres or more";
        if (!(step.sharpness >= 0.0f && step.sharpness <= 1.0f)) return "sharpness must be 0 to 1";
    }
    return std::nullopt;
}

void RecipeArea::add(const RecipeArea& other) {
    if (everywhere || other.nowhere()) return; // (all already, or nothing to add)
    if (other.everywhere) {
        everywhere = true;
        return;
    }
    if (nowhere()) {
        *this = other;
        return;
    }
    x0 = std::min(x0, other.x0);
    z0 = std::min(z0, other.z0);
    x1 = std::max(x1, other.x1);
    z1 = std::max(z1, other.z1);
}

namespace {
constexpr RecipeArea k_nowhere{false, 0.0, 0.0, -1.0, -1.0};
}

RecipeArea recipe_step_area(const RecipeStep& step) {
    if (!step.enabled || !(step.strength > 0.0f)) return k_nowhere;
    RecipeArea area;
    if (takes_map(step.kind)) {
        area = {false, std::min(step.from.x, step.to.x), std::min(step.from.z, step.to.z),
                std::max(step.from.x, step.to.x), std::max(step.from.z, step.to.z)};
    }
    if (step.outline.size() >= 3) {
        RecipeArea box{false, step.outline[0].x, step.outline[0].z, step.outline[0].x, step.outline[0].z};
        for (const GroundPoint& p : step.outline) {
            box.x0 = std::min(box.x0, p.x);
            box.z0 = std::min(box.z0, p.z);
            box.x1 = std::max(box.x1, p.x);
            box.z1 = std::max(box.z1, p.z);
        }
        if (area.everywhere) {
            area = box;
        } else { // (a map's rectangle cut by the outline)
            area = {false, std::max(area.x0, box.x0), std::max(area.z0, box.z0), std::min(area.x1, box.x1),
                    std::min(area.z1, box.z1)};
            if (area.x1 < area.x0 || area.z1 < area.z0) return k_nowhere;
        }
    }
    return area;
}

bool recipe_steps_alike(const RecipeStep& a, const RecipeStep& b) {
    if (a.kind != b.kind || a.enabled != b.enabled || a.strength != b.strength || a.outline != b.outline ||
        a.falloff != b.falloff) {
        return false;
    }
    switch (a.kind) {
    case RecipeStepKind::import:
    case RecipeStepKind::stamp:
        return a.file == b.file && a.from == b.from && a.to == b.to && a.low == b.low && a.high == b.high;
    case RecipeStepKind::noise:
        return a.amount == b.amount && a.wavelength == b.wavelength && a.octaves == b.octaves && a.seed == b.seed &&
               a.ridged == b.ridged;
    case RecipeStepKind::terrace:
        return a.amount == b.amount && a.sharpness == b.sharpness;
    case RecipeStepKind::raise:
        return a.amount == b.amount;
    case RecipeStepKind::flatten:
        return a.height == b.height;
    }
    return false;
}

bool RecipeStep::operator==(const RecipeStep& other) const {
    return name == other.name && (!takes_map(kind) || made_with == other.made_with) && recipe_steps_alike(*this, other);
}

RecipeChange recipe_change(const GroundRecipe& before, const GroundRecipe& after) {
    RecipeChange change;
    const usize shared = std::min(before.steps.size(), after.steps.size());
    while (change.first < shared && recipe_steps_alike(before.steps[change.first], after.steps[change.first])) {
        ++change.first;
    }
    while (change.last < shared - change.first &&
           recipe_steps_alike(before.steps[before.steps.size() - 1 - change.last],
                              after.steps[after.steps.size() - 1 - change.last])) {
        ++change.last;
    }
    return change;
}

RecipeArea recipe_changed_area(const GroundRecipe& before, const GroundRecipe& after) {
    // The steps both lists start with leave the same ground, and those both end with are each a
    // rule of the place and the height under it: the ground differs only where a step between
    // them lies, in either list.
    const RecipeChange change = recipe_change(before, after);
    RecipeArea area = k_nowhere;
    for (usize i = change.first; i + change.last < before.steps.size(); ++i) area.add(recipe_step_area(before.steps[i]));
    for (usize i = change.first; i + change.last < after.steps.size(); ++i) area.add(recipe_step_area(after.steps[i]));
    return area;
}

float recipe_step_weight(const RecipeStep& step, double x, double z) {
    if (!step.enabled || !(step.strength > 0.0f)) return 0.0f;
    double inside = std::numeric_limits<double>::max();
    if (takes_map(step.kind)) inside = inside_rectangle(step, x, z);
    if (step.outline.size() >= 3) inside = std::min(inside, inside_outline(step.outline, x, z));
    if (inside < 0.0) return 0.0f;
    if (!(step.falloff > 0.0f) || inside >= static_cast<double>(step.falloff)) return step.strength;
    const double t = inside / static_cast<double>(step.falloff);
    return step.strength * static_cast<float>(t * t * (3.0 - 2.0 * t));
}

float recipe_noise(double x, double z, u32 seed) {
    const double fx = std::floor(x), fz = std::floor(z);
    const i64 i = static_cast<i64>(fx), j = static_cast<i64>(fz);
    const double a = x - fx, b = z - fz;
    const double u = a * a * a * (a * (a * 6.0 - 15.0) + 10.0);
    const double v = b * b * b * (b * (b * 6.0 - 15.0) + 10.0);
    const double near = lattice(i, j, seed) + (lattice(i + 1, j, seed) - lattice(i, j, seed)) * u;
    const double far = lattice(i, j + 1, seed) + (lattice(i + 1, j + 1, seed) - lattice(i, j + 1, seed)) * u;
    return static_cast<float>(near + (far - near) * v);
}

float recipe_step_height(const RecipeStep& step, const HeightMap* map, double x, double z, float h) {
    const float weight = recipe_step_weight(step, x, z);
    if (!(weight > 0.0f)) return h;
    float to = h;
    switch (step.kind) {
    case RecipeStepKind::import:
    case RecipeStepKind::stamp: {
        if (map == nullptr || map->width == 0 || map->height == 0) return h;
        const double u = (x - step.from.x) / (step.to.x - step.from.x);
        const double v = (z - step.from.z) / (step.to.z - step.from.z);
        const float grey = map->at(u, v);
        const float metres = step.low + (step.high - step.low) * grey;
        to = step.kind == RecipeStepKind::import ? metres : h + metres;
        break;
    }
    case RecipeStepKind::noise: {
        double sum = 0.0, high = 0.0, scale = 1.0 / static_cast<double>(step.wavelength), gain = 1.0;
        for (u32 o = 0; o < step.octaves; ++o) {
            double n = static_cast<double>(recipe_noise(x * scale, z * scale, step.seed + o * 7919u));
            if (step.ridged) n = 1.0 - 2.0 * std::abs(n);
            sum += n * gain;
            high += gain;
            scale *= 2.0;
            gain *= 0.5;
        }
        to = h + step.amount * static_cast<float>(sum / high);
        break;
    }
    case RecipeStepKind::terrace: {
        const double tread = static_cast<double>(step.amount);
        const double at = static_cast<double>(h) / tread;
        const double floor = std::floor(at), part = at - floor;
        // Sharp: the riser in the last (1 - sharpness) of the step, the tread level before it.
        const double riser = std::max(1.0 - static_cast<double>(step.sharpness), 1.0e-3);
        const double t = std::clamp((part - (1.0 - riser)) / riser, 0.0, 1.0);
        to = static_cast<float>((floor + t * t * (3.0 - 2.0 * t)) * tread);
        break;
    }
    case RecipeStepKind::raise:
        to = h + step.amount;
        break;
    case RecipeStepKind::flatten:
        to = step.height;
        break;
    }
    return h + (to - h) * weight;
}

float recipe_height(const GroundRecipe& recipe, RecipeMaps maps, double x, double z, float base) {
    float h = base;
    for (usize i = 0; i < recipe.steps.size(); ++i) {
        h = recipe_step_height(recipe.steps[i], i < maps.size() ? maps[i] : nullptr, x, z, h);
    }
    return h;
}

} // namespace giant::world
