#include "road_scars.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace giant::editor {

namespace {

world::CellCoord cell_of(double x, double z) {
    return {static_cast<i32>(std::floor(x / world::k_cell_size)), static_cast<i32>(std::floor(z / world::k_cell_size))};
}

// A small seeded generator (the scars' look varies dent to dent, the same for the same seed).
struct Dice {
    u32 state;
    u32 next() {
        state = state * 1664525u + 1013904223u;
        u32 x = state;
        x ^= x >> 16;
        x *= 0x7feb352du;
        x ^= x >> 15;
        return x;
    }
    float unit() { return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); } // [0, 1)
};

bool surfaced_step(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface != world::PathSurface::plain &&
           s.path.size() >= 2;
}

// Where (du, dv) lies in a dent's frame: along its length (yaw) and across.
void dent_frame(const world::Dent& dent, double dx, double dz, double& du, double& dv) {
    const double c = std::cos(static_cast<double>(dent.yaw)), s = std::sin(static_cast<double>(dent.yaw));
    du = dx * c + dz * s;
    dv = dz * c - dx * s;
}

// The ground's lowest and highest under a decal's stamp (its middle and three rings of eight
// points out to its edge, turned as it is), or none where there is no ground at its middle.
bool stamp_span(const world::Terrain& terrain, const render::Decal& decal, double& low, double& high) {
    const std::optional<double> mid = terrain.height_at(decal.position.x, decal.position.z);
    if (!mid) return false;
    low = high = *mid;
    const Vec3 along = rotate(decal.rotation, Vec3{0.5f * decal.size.x, 0.0f, 0.0f});
    const Vec3 across = rotate(decal.rotation, Vec3{0.0f, 0.0f, 0.5f * decal.size.z});
    // (Three rings: a crater's rim stands inside the stamp's edge.)
    for (int k = 0; k < 24; ++k) {
        const double ring = 0.4 + 0.3 * static_cast<double>(k / 8);
        const double a = static_cast<double>(k % 8) * (std::numbers::pi / 4.0) + 0.2 * static_cast<double>(k / 8);
        const double cu = ring * std::cos(a), cv = ring * std::sin(a);
        const double x = decal.position.x + cu * static_cast<double>(along.x) + cv * static_cast<double>(across.x);
        const double z = decal.position.z + cu * static_cast<double>(along.z) + cv * static_cast<double>(across.z);
        const std::optional<double> h = terrain.height_at(x, z);
        if (!h) continue;
        low = std::min(low, *h);
        high = std::max(high, *h);
    }
    return true;
}

} // namespace

bool fit_decal_box(const world::Terrain& terrain, render::Decal& decal, double floor, double under, double over) {
    double low = 0.0, high = 0.0;
    if (!stamp_span(terrain, decal, low, high)) return false;
    low = std::min(low, floor) - under;
    high += over;
    const double y = 0.5 * (low + high);
    const auto size = static_cast<float>(high - low);
    if (decal.position.y == y && decal.size.y == size) return false;
    decal.position.y = y;
    decal.size.y = size;
    return true;
}

namespace {

bool fit_box(const world::Terrain& terrain, render::Decal& decal, double floor) {
    return fit_decal_box(terrain, decal, floor);
}

// Lays a chunk on the ground: lying along the slope under it (a slab thrown onto a crater's rim
// lies on the rim, not level over it with an end in the air), no corner of it under the ground
// beneath it. False where there is no ground.
bool lay(const world::Terrain& terrain, RoadChunk& c) {
    if (!terrain.height_at(c.position.x, c.position.z)) return false;
    {
        // The ground's slope across the slab (its half size either way, at least a ground square's
        // worth so a small chunk does not take a single square's tilt for the slope).
        const double e = std::max(0.5 * static_cast<double>(std::max(c.size.x, c.size.z)), 0.25);
        const auto h = [&](double dx, double dz) { return terrain.height_at(c.position.x + dx, c.position.z + dz); };
        const std::optional<double> x0 = h(-e, 0.0), x1 = h(e, 0.0), z0 = h(0.0, -e), z1 = h(0.0, e);
        Quat slope{};
        if (x0 && x1 && z0 && z1) {
            const Vec3 up = normalize_or_zero(Vec3{static_cast<float>((*x0 - *x1) / (2.0 * e)), 1.0f, static_cast<float>((*z0 - *z1) / (2.0 * e))});
            const Vec3 axis = Vec3{up.z, 0.0f, -up.x}; // (cross of straight up and the ground's up)
            const float len = std::sqrt(length_squared(axis));
            if (len > 1e-5f && up.y > 0.0f) slope = quat_from_axis_angle(axis * (1.0f / len), std::atan2(len, up.y));
        }
        c.rotation = normalize(slope * c.own);
    }
    double top = std::numeric_limits<double>::lowest();
    for (int k = 0; k < 8; ++k) {
        const Vec3 corner{(k & 1) != 0 ? 0.5f * c.size.x : -0.5f * c.size.x, (k & 2) != 0 ? 0.5f * c.size.y : -0.5f * c.size.y,
                          (k & 4) != 0 ? 0.5f * c.size.z : -0.5f * c.size.z};
        const Vec3 at = rotate(c.rotation, corner);
        const std::optional<double> h =
            terrain.height_at(c.position.x + static_cast<double>(at.x), c.position.z + static_cast<double>(at.z));
        if (!h) continue;
        top = std::max(top, *h - static_cast<double>(at.y));
    }
    if (top == std::numeric_limits<double>::lowest()) return false;
    c.position.y = top; // (the slab's middle: its lowest corner on the highest ground under the corners)
    return true;
}

} // namespace

float RoadScars::cover_under(const PhysicsState::DentMark& d, bool road) {
    float most = 0.0f;
    const double r = 0.7 * d.dent.radius;
    for (int k = 0; k <= 8; ++k) {
        const double a = static_cast<double>(k) * (std::numbers::pi / 4.0);
        const double x = k == 0 ? d.x : d.x + r * std::cos(a), z = k == 0 ? d.z : d.z + r * std::sin(a);
        const auto t = m_tiles.find(cell_of(x, z));
        if (t == m_tiles.end()) continue;
        m_runs.clear();
        for (const world::PathRun& run : t->second.runs) {
            if ((m_paths[run.path].surface == world::PathSurface::road) == road) m_runs.push_back(run);
        }
        if (m_runs.empty()) continue;
        float cover = 0.0f;
        world::path_cover_runs(m_paths, m_runs, x, z, 1.0, 1, {&cover, 1});
        most = std::max(most, cover);
    }
    return most;
}

void RoadScars::settle(const PhysicsState::DentMark& d, const world::Terrain& terrain) {
    // Scars wholly inside the new bowl (its ellipse): gone, its own takes their place. Chunks
    // within its reach: crushed in the bowl, laid on the ground as it now is past it. Decals it
    // reaches: their boxes fitted to the ground under them again.
    // (Plus a ground square: a point just past the samples it moved stands on a square it tilted.)
    const double reach = world::dent_reach(d.dent) + 1.5 * terrain.spacing();
    const double half_length = d.dent.radius * static_cast<double>(std::max(1.0f, d.dent.stretch));
    const double half_width = d.dent.radius;
    const double floor = terrain.height_at(d.x, d.z).value_or(0.0);
    for (auto it = m_scars.begin(); it != m_scars.end();) {
        RoadScar& s = *it;
        double du = 0.0, dv = 0.0;
        dent_frame(d.dent, s.x - d.x, s.z - d.z, du, dv);
        if (half_width > s.radius) {
            const double a = du / (half_length - s.radius), b = dv / (half_width - s.radius);
            if (a * a + b * b <= 1.0) {
                m_changed.push_back(s.cell);
                it = m_scars.erase(it);
                continue;
            }
        }
        const double apart = std::sqrt(du * du + dv * dv);
        if (apart > reach + 2.0 * s.radius * 1.5) { // (its decals reach 1.3 of its radius, chunks 1.5)
            ++it;
            continue;
        }
        bool changed = false;
        for (auto c = s.chunks.begin(); c != s.chunks.end();) {
            double cu = 0.0, cv = 0.0;
            dent_frame(d.dent, c->position.x - d.x, c->position.z - d.z, cu, cv);
            if (std::sqrt(cu * cu + cv * cv) > reach) {
                ++c;
                continue;
            }
            changed = true;
            const double a = cu / (0.8 * half_length), b = cv / (0.8 * half_width);
            if (a * a + b * b <= 1.0 || !lay(terrain, *c)) {
                c = s.chunks.erase(c); // (crushed under it)
                continue;
            }
            ++c;
        }
        for (render::Decal& decal : s.decals) {
            const double ex = decal.position.x - d.x, ez = decal.position.z - d.z;
            const double extent = 0.5 * std::sqrt(static_cast<double>(decal.size.x * decal.size.x + decal.size.z * decal.size.z));
            if (std::sqrt(ex * ex + ez * ez) > reach + extent) continue; // (its ground unchanged)
            if (fit_box(terrain, decal, floor)) changed = true;
        }
        if (changed) m_changed.push_back(s.cell);
        ++it;
    }
}

void RoadScars::scar(const PhysicsState::DentMark& d, bool road, const world::Terrain& terrain, bool cracks_only) {
    const world::Dent& dent = d.dent;
    const std::optional<double> ground = terrain.height_at(d.x, d.z);
    if (!ground) return;
    RoadScar s;
    s.x = d.x;
    s.z = d.z;
    s.cell = cell_of(d.x, d.z);
    s.radius = dent.radius * static_cast<double>(std::max(1.0f, dent.stretch));
    s.road = road;
    if (road) {
        // The road whose cover is most here gives the look (the chunks' colour).
        float best = -1.0f;
        const auto t = m_tiles.find(s.cell);
        if (t != m_tiles.end()) {
            for (const world::PathRun& run : t->second.runs) {
                if (m_paths[run.path].surface != world::PathSurface::road) continue;
                m_runs.assign(1, run);
                float c = 0.0f;
                world::path_cover_runs(m_paths, m_runs, d.x, d.z, 1.0, 1, {&c, 1});
                if (c > best && run.path < m_looks.size()) {
                    best = c;
                    s.look = m_looks[run.path].first;
                    s.roughness = m_looks[run.path].second;
                    if (m_recipe != nullptr && run.path < m_steps.size() && m_steps[run.path] < m_recipe->steps.size()) {
                        const world::RecipeStep& step = m_recipe->steps[m_steps[run.path]];
                        s.chunk_color = step.road_color;
                        s.maps = step.road_maps;
                        s.dry_roughness = step.road_dry_roughness;
                        s.image = road_image_look(step);
                    }
                }
            }
        }
    } else {
        s.look = {0.07f, 0.05f, 0.035f}; // (churned mud)
    }
    Dice dice{m_seed = m_seed * 747796405u + 2891336453u};
    const float stretch = std::max(1.0f, dent.stretch);
    const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -dent.yaw); // (its length along x)
    const auto box = [&](float across, float along) {
        render::Decal decal;
        decal.position = {d.x, *ground, d.z};
        decal.rotation = turn;
        decal.size = {along, 1.0f, across};
        decal.seed = dice.next();
        fit_box(terrain, decal, *ground); // (from under the bowl's floor to over its rim, on any slope)
        return decal;
    };
    const float r = static_cast<float>(dent.radius);
    if (road) {
        // Cracks over the bowl and out past the rim, the broken middle darker and rougher.
        render::Decal cracks = box(2.6f * r, 2.6f * r * stretch);
        cracks.shape = render::DecalShape::cracks;
        cracks.base_color = s.look * 0.35f;
        cracks.roughness = 0.95f;
        cracks.opacity = 0.9f;
        cracks.softness = 0.15f;
        s.decals.push_back(cracks);
    }
    if (road && !cracks_only) {
        render::Decal broken = box(1.4f * r, 1.4f * r * stretch);
        broken.shape = render::DecalShape::splat;
        broken.base_color = s.look * 0.6f + Vec3{0.03f, 0.028f, 0.024f}; // (the bed under the asphalt)
        broken.roughness = 0.97f;
        broken.opacity = 0.85f;
        broken.softness = 0.3f;
        s.decals.push_back(broken);
        // Chunks over the rim: slabs of the road, tilted as they landed.
        const u32 count = std::clamp<u32>(static_cast<u32>(std::lround(dent.radius * (stretch > 1.0f ? 0.6 : 1.5))), 2u,
                                          k_most_chunks);
        const float thick = std::clamp(0.03f * r, 0.08f, 0.3f);
        const double cy = std::cos(static_cast<double>(dent.yaw)), sy = std::sin(static_cast<double>(dent.yaw));
        for (u32 k = 0; k < count; ++k) {
            const double a = 2.0 * std::numbers::pi * (static_cast<double>(k) + static_cast<double>(dice.unit())) /
                             static_cast<double>(count);
            const double out = dent.radius * (1.05 + 0.45 * static_cast<double>(dice.unit()));
            const double lx = std::cos(a) * out * static_cast<double>(stretch), lz = std::sin(a) * out;
            RoadChunk c;
            // (Up to 1.6 m: a wider plate bridges the rim's curve with an end in the air.)
            const float w = std::clamp(r * (0.12f + 0.16f * dice.unit()), 0.15f, 1.6f);
            c.size = {w, thick, w * (0.5f + 0.5f * dice.unit())};
            c.position = {d.x + lx * cy - lz * sy, 0.0, d.z + lx * sy + lz * cy};
            const Quat yaw = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 6.2831853f * dice.unit());
            Vec3 axis = normalize_or_zero(Vec3{dice.unit() - 0.5f, 0.0f, dice.unit() - 0.5f});
            if (length_squared(axis) < 0.5f) axis = {1.0f, 0.0f, 0.0f};
            const Quat tilt = quat_from_axis_angle(axis, 0.2f * dice.unit());
            c.own = normalize(tilt * yaw);
            c.rotation = c.own;
            if (lay(terrain, c)) s.chunks.push_back(c);
        }
    } else if (!road) {
        // Churned mud: a wet dark splat over the bowl.
        render::Decal mud = box(2.2f * r, 2.2f * r * stretch);
        mud.shape = render::DecalShape::splat;
        mud.base_color = s.look;
        mud.roughness = 0.35f;
        mud.opacity = 0.9f;
        mud.softness = 0.25f;
        s.decals.push_back(mud);
    }
    if (m_scars.size() >= k_max_scars) {
        m_changed.push_back(m_scars.front().cell);
        m_scars.erase(m_scars.begin());
    }
    m_changed.push_back(s.cell);
    m_scars.push_back(std::move(s));
}

void RoadScars::clear() {
    for (const RoadScar& s : m_scars) m_changed.push_back(s.cell);
    m_scars.clear();
}

void RoadScars::update(std::span<const PhysicsState::DentMark> dents, const world::GroundRecipe& recipe,
                       const world::Terrain& terrain, bool simulating, u64 runs, u64 scene) {
    // The roads and trails, followed every frame (on a recipe's change, not on a stomp's frame).
    if (!world::same_surfaced_paths(m_paths, recipe)) {
        const world::PathsChange change = world::follow_surfaced_paths(m_paths, recipe);
        (void)world::follow_path_tiles(m_tiles, m_paths, change, world::k_cell_size);
    }
    m_looks.clear();
    m_steps.clear();
    m_recipe = &recipe;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!surfaced_step(s)) continue;
        const usize k = m_looks.size();
        const Vec3 tint = k < m_tints.size() ? m_tints[k] : Vec3{1.0f, 1.0f, 1.0f};
        m_looks.emplace_back(Vec3{s.road_color.x * tint.x, s.road_color.y * tint.y, s.road_color.z * tint.z}, s.road_roughness);
        m_steps.push_back(static_cast<u32>(&s - recipe.steps.data()));
    }
    if (!simulating || runs != m_runs_seen || scene != m_scene_seen) {
        clear();
        m_runs_seen = runs;
        m_scene_seen = scene;
        if (!simulating) return;
    }
    for (const PhysicsState::DentMark& d : dents) {
        if (!(d.dent.radius > 0.0)) continue;
        settle(d, terrain);
        if (m_paths.empty()) continue;
        if (cover_under(d, true) >= k_min_cover) {
            scar(d, true, terrain);
        } else if (cover_under(d, false) >= k_min_cover) {
            scar(d, false, terrain);
        }
    }
}

void RoadScars::knock(std::span<const PhysicsState::GroundKnock> knocks, const world::Terrain& terrain) {
    if (m_paths.empty()) return;
    for (const PhysicsState::GroundKnock& k : knocks) {
        const std::optional<double> ground = terrain.height_at(k.at.x, k.at.z);
        // (Told some way under it when what fell was fast: a step's way at 180 m/s.)
        if (!ground || !(k.at.y < *ground + 0.6 && k.at.y > *ground - 3.0)) continue;
        // (As wide as a blow of its size breaks: half a metre across for a car let fall, 3 m for a storey.)
        PhysicsState::DentMark d;
        d.x = k.at.x;
        d.z = k.at.z;
        d.dent.radius = std::clamp(0.25 * std::cbrt(static_cast<double>(k.impulse) / 10000.0), 0.25, 1.5);
        d.dent.yaw = 0.0f;
        const bool broken = std::any_of(m_scars.begin(), m_scars.end(), [&](const RoadScar& s) {
            return std::hypot(s.x - d.x, s.z - d.z) < 0.8 * std::max(s.radius, d.dent.radius) && s.radius > 0.7 * d.dent.radius;
        });
        if (broken || cover_under(d, true) < k_min_cover) continue;
        scar(d, true, terrain, true);
    }
}

void RoadScars::on(world::CellCoord cell, std::vector<const RoadScar*>& out) const {
    for (const RoadScar& s : m_scars) {
        if (s.cell == cell) out.push_back(&s);
    }
}

std::vector<world::CellCoord> RoadScars::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    std::sort(out.begin(), out.end(), [](world::CellCoord a, world::CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace giant::editor
