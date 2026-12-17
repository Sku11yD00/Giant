#include "road_scars.h"

#include <algorithm>
#include <cmath>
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

} // namespace

float RoadScars::cover_under(const PhysicsState::DentMark& d, bool road) const {
    float most = 0.0f;
    const double r = 0.7 * d.dent.radius;
    float cover = 0.0f;
    std::vector<world::PathRun> runs;
    for (int k = 0; k <= 8; ++k) {
        const double a = static_cast<double>(k) * (std::numbers::pi / 4.0);
        const double x = k == 0 ? d.x : d.x + r * std::cos(a), z = k == 0 ? d.z : d.z + r * std::sin(a);
        const auto t = m_tiles.find(cell_of(x, z));
        if (t == m_tiles.end()) continue;
        runs.clear();
        for (const world::PathRun& run : t->second.runs) {
            if ((m_paths[run.path].surface == world::PathSurface::road) == road) runs.push_back(run);
        }
        if (runs.empty()) continue;
        cover = 0.0f;
        world::path_cover_runs(m_paths, runs, x, z, 1.0, 1, {&cover, 1});
        most = std::max(most, cover);
    }
    return most;
}

void RoadScars::settle(const PhysicsState::DentMark& d, const world::Terrain& terrain) {
    // Scars wholly inside the new bowl: gone (its own takes their place). Chunks within its
    // reach: crushed in the bowl, laid on the ground as it now is past it. Decals' boxes made
    // deep enough for the ground under them.
    // (Plus a ground square: a point just past the samples it moved stands on a square it tilted.)
    const double reach = world::dent_reach(d.dent) + 1.5 * terrain.spacing();
    const double bowl = d.dent.radius * static_cast<double>(std::max(1.0f, d.dent.stretch));
    for (auto it = m_scars.begin(); it != m_scars.end();) {
        RoadScar& s = *it;
        const double dx = s.x - d.x, dz = s.z - d.z;
        const double apart = std::sqrt(dx * dx + dz * dz);
        if (apart + s.radius <= bowl) {
            m_changed.push_back(s.cell);
            it = m_scars.erase(it);
            continue;
        }
        if (apart > reach + 3.0 * s.radius) {
            ++it;
            continue;
        }
        bool changed = false;
        for (auto c = s.chunks.begin(); c != s.chunks.end();) {
            const double cx = c->position.x - d.x, cz = c->position.z - d.z;
            const double r = std::sqrt(cx * cx + cz * cz);
            if (r > reach) {
                ++c;
                continue;
            }
            changed = true;
            const std::optional<double> h = terrain.height_at(c->position.x, c->position.z);
            if (r < 0.8 * d.dent.radius || !h) {
                c = s.chunks.erase(c); // (crushed under it)
                continue;
            }
            c->position.y = *h + 0.5 * static_cast<double>(c->size.y);
            ++c;
        }
        for (render::Decal& decal : s.decals) {
            const std::optional<double> h = terrain.height_at(decal.position.x, decal.position.z);
            if (!h) continue;
            // (Its box from above the rim to below the bowl.)
            const double top = std::max(decal.position.y + 0.5 * static_cast<double>(decal.size.y), *h + 1.0);
            const double bottom = std::min(decal.position.y - 0.5 * static_cast<double>(decal.size.y),
                                           *h - static_cast<double>(d.dent.depth) - 1.0);
            decal.position.y = 0.5 * (top + bottom);
            decal.size.y = static_cast<float>(top - bottom);
            changed = true;
        }
        if (changed) m_changed.push_back(s.cell);
        ++it;
    }
}

void RoadScars::scar(const PhysicsState::DentMark& d, bool road, const world::Terrain& terrain) {
    const world::Dent& dent = d.dent;
    const std::optional<double> ground = terrain.height_at(d.x, d.z);
    if (!ground) return;
    // The road whose cover is most here gives the look (the chunks' colour).
    RoadScar s;
    s.x = d.x;
    s.z = d.z;
    s.cell = cell_of(d.x, d.z);
    s.radius = dent.radius * static_cast<double>(std::max(1.0f, dent.stretch));
    s.road = road;
    {
        float best = -1.0f;
        std::vector<world::PathRun> runs(1);
        const auto t = m_tiles.find(s.cell);
        if (t != m_tiles.end()) {
            for (const world::PathRun& run : t->second.runs) {
                if ((m_paths[run.path].surface == world::PathSurface::road) != road) continue;
                runs[0] = run;
                float c = 0.0f;
                world::path_cover_runs(m_paths, runs, d.x, d.z, 1.0, 1, {&c, 1});
                if (c > best) {
                    best = c;
                    s.look = m_steps[run.path].road_color;
                    s.roughness = m_steps[run.path].road_roughness;
                }
            }
        }
        if (!road) s.look = {0.07f, 0.05f, 0.035f}; // (churned mud)
    }
    Dice dice{m_seed = m_seed * 747796405u + 2891336453u};
    const float stretch = std::max(1.0f, dent.stretch);
    const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -dent.yaw); // (its length along x)
    const double depth = static_cast<double>(dent.depth);
    const auto box = [&](float across, float along) {
        render::Decal decal;
        decal.position = {d.x, *ground + 0.5, d.z};
        decal.rotation = turn;
        decal.size = {along, static_cast<float>(depth + 3.0), across};
        decal.seed = dice.next();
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
        const float thick = std::clamp(0.03f * r, 0.08f, 0.6f);
        for (u32 k = 0; k < count; ++k) {
            const double a = 2.0 * std::numbers::pi * (static_cast<double>(k) + static_cast<double>(dice.unit())) /
                             static_cast<double>(count);
            const double out = dent.radius * (1.05 + 0.45 * static_cast<double>(dice.unit()));
            const double lx = std::cos(a) * out * static_cast<double>(stretch), lz = std::sin(a) * out;
            const double cy = std::cos(static_cast<double>(dent.yaw)), sy = std::sin(static_cast<double>(dent.yaw));
            const double x = d.x + lx * cy - lz * sy, z = d.z + lx * sy + lz * cy;
            const std::optional<double> h = terrain.height_at(x, z);
            if (!h) continue;
            RoadChunk c;
            const float w = std::clamp(r * (0.12f + 0.16f * dice.unit()), 0.15f, 3.0f);
            c.size = {w, thick, w * (0.5f + 0.5f * dice.unit())};
            c.position = {x, *h + 0.5 * static_cast<double>(thick), z};
            const Quat yaw = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 6.2831853f * dice.unit());
            Vec3 axis = normalize_or_zero(Vec3{dice.unit() - 0.5f, 0.0f, dice.unit() - 0.5f});
            if (length_squared(axis) < 0.5f) axis = {1.0f, 0.0f, 0.0f};
            const Quat tilt = quat_from_axis_angle(axis, 0.5f * dice.unit());
            c.rotation = normalize(tilt * yaw);
            s.chunks.push_back(c);
        }
    } else {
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

void RoadScars::update(std::span<const PhysicsState::DentMark> dents, const world::GroundRecipe& recipe,
                       const world::Terrain& terrain, bool simulating) {
    if (!simulating) {
        for (const RoadScar& s : m_scars) m_changed.push_back(s.cell);
        m_scars.clear();
        return;
    }
    if (dents.empty()) return;
    if (!world::same_surfaced_paths(m_paths, recipe)) {
        m_paths = world::surfaced_paths(recipe);
        m_steps.clear();
        for (const world::RecipeStep& s : recipe.steps) {
            if (surfaced_step(s)) m_steps.push_back(s);
        }
        m_tiles = world::path_tiles(m_paths, world::k_cell_size);
    } else {
        // (The same lines; a look may have changed.)
        usize k = 0;
        for (const world::RecipeStep& s : recipe.steps) {
            if (surfaced_step(s) && k < m_steps.size()) m_steps[k++] = s;
        }
    }
    for (const PhysicsState::DentMark& d : dents) {
        settle(d, terrain);
        if (m_paths.empty() || !(d.dent.radius > 0.0)) continue;
        if (cover_under(d, true) >= k_min_cover) {
            scar(d, true, terrain);
        } else if (cover_under(d, false) >= k_min_cover) {
            scar(d, false, terrain);
        }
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
