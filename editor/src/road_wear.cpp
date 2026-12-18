#include "road_wear.h"

#include "road_scars.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace giant::editor {

namespace {

u64 mix(u64 x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}

u64 bits_of(double v) {
    u64 b = 0;
    std::memcpy(&b, &v, sizeof b);
    return b;
}

u64 bits_of(float v) {
    u32 b = 0;
    std::memcpy(&b, &v, sizeof b);
    return b;
}

// A unit number from a hash and a salt.
float unit(u64 h, u64 salt) { return static_cast<float>(mix(h ^ (salt * 0x9e3779b97f4a7c15ull)) >> 40) * (1.0f / 16777216.0f); }

bool surfaced_step(const world::RecipeStep& s) {
    return s.enabled && s.kind == world::RecipeStepKind::path && s.surface != world::PathSurface::plain &&
           s.path.size() >= 2;
}

enum class Kind : u64 { crack = 1, patch, pothole, rut_left, rut_right, mud };

// How far a dent's bowl clears: a decal whose middle lies in its ellipse, shrunk by the decal's
// half size (wholly inside), is gone.
void dent_frame(const world::Dent& dent, double dx, double dz, double& du, double& dv) {
    const double c = std::cos(static_cast<double>(dent.yaw)), s = std::sin(static_cast<double>(dent.yaw));
    du = dx * c + dz * s;
    dv = dz * c - dx * s;
}

} // namespace

void RoadWear::follow(const world::GroundRecipe& recipe) {
    if (!world::same_surfaced_paths(m_paths, recipe)) {
        m_paths = world::surfaced_paths(recipe);
        m_path_tiles = world::path_tiles(m_paths, world::k_cell_size);
    }
    // The styles (cheap: a few numbers a path, no allocation once sized).
    m_styles.resize(m_paths.size());
    usize k = 0;
    u64 key = 0x7ea4u;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!surfaced_step(s) || k >= m_styles.size()) continue;
        Style& st = m_styles[k++];
        st.wear = s.wear;
        st.color = s.road_color;
        st.roughness = s.road_roughness;
        st.seed = mix(bits_of(s.path.front().x) ^ mix(bits_of(s.path.front().z)));
        key = mix(key ^ bits_of(st.wear)) ^ mix(bits_of(st.color.x) ^ (bits_of(st.color.y) << 21) ^ (bits_of(st.color.z) << 42)) ^
              mix(bits_of(st.roughness) + k);
    }
    m_styles_key = key;
}

void RoadWear::invalidate(world::CellCoord cell) {
    const auto t = m_tiles.find(cell);
    if (t != m_tiles.end()) t->second.key = 0;
}

void RoadWear::build(world::CellCoord cell, const world::Terrain& terrain) {
    Tile& tile = m_tiles[cell];
    const auto pt = m_path_tiles.find(cell);
    tile.key = pt == m_path_tiles.end() ? 1 : (mix(pt->second.key ^ m_styles_key) | 1);
    tile.decals.clear();
    tile.ids.clear();
    m_changed.push_back(cell);
    ++m_built;
    if (pt == m_path_tiles.end()) return;
    const double cx0 = cell.x * world::k_cell_size, cz0 = cell.z * world::k_cell_size;
    const double cx1 = cx0 + world::k_cell_size, cz1 = cz0 + world::k_cell_size;
    for (const world::PathRun& run : pt->second.runs) {
        if (run.path >= m_paths.size() || run.path >= m_styles.size()) continue;
        const world::SurfacedPath& path = m_paths[run.path];
        const Style& style = m_styles[run.path];
        if (!(style.wear > 0.0f)) continue;
        const bool road = path.surface == world::PathSurface::road;
        const auto wear = static_cast<double>(style.wear);
        for (usize s = run.first; s <= run.last && s + 1 < path.line.size(); ++s) {
            const world::RecipePathSample &a = path.line[s], &b = path.line[s + 1];
            const double span = b.along - a.along;
            if (!(span > 0.0)) continue;
            const double dx = (b.x - a.x) / span, dz = (b.z - a.z) / span; // (a metre along)
            const double run_len = std::sqrt(dx * dx + dz * dz);
            if (!(run_len > 0.0)) continue;
            const double tx = dx / run_len, tz = dz / run_len; // along
            const float yaw = static_cast<float>(std::atan2(tz, tx));
            // One slot a metre of the path, belonging to the tile its middle lies on.
            for (double m = std::ceil(a.along); m < b.along; m += 1.0) {
                const double f = (m - a.along) / span;
                const double mx = a.x + (b.x - a.x) * f, mz = a.z + (b.z - a.z) * f;
                if (mx < cx0 || mx >= cx1 || mz < cz0 || mz >= cz1) continue;
                const double half = 0.5 * static_cast<double>(a.width + (b.width - a.width) * static_cast<float>(f));
                const u64 slot = mix(style.seed ^ static_cast<u64>(static_cast<i64>(m)));
                const auto place = [&](Kind kind, float along, float across, double offset, float turn) {
                    render::Decal d;
                    d.position = {mx - tz * offset, 0.0, mz + tx * offset};
                    d.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -(yaw + turn));
                    d.size = {along, 1.0f, across};
                    d.seed = static_cast<u32>(mix(slot ^ static_cast<u64>(kind)));
                    return d;
                };
                // Somewhere across the surface that keeps a stamp of half size `h` on it.
                const auto offset_for = [&](Kind kind, double h) {
                    const double room = std::max(0.0, half - h);
                    return (2.0 * static_cast<double>(unit(slot, static_cast<u64>(kind) * 7 + 1)) - 1.0) * room;
                };
                const auto keep = [&](Kind kind, render::Decal d) {
                    const u64 id = mix(slot ^ (static_cast<u64>(kind) << 56) ^ run.path);
                    if (m_cleared.count(id) != 0) return;
                    const double floor = terrain.height_at(d.position.x, d.position.z).value_or(0.0);
                    if (!fit_decal_box(terrain, d, floor, 0.5, 0.3)) return; // (no ground: none)
                    tile.decals.push_back(d);
                    tile.ids.push_back(id);
                };
                const auto roll = [&](Kind kind, double rate) {
                    return static_cast<double>(unit(slot, static_cast<u64>(kind))) < rate * wear;
                };
                const auto r = [&](Kind kind, u64 salt) { return unit(slot, static_cast<u64>(kind) * 131 + salt); };
                if (road) {
                    if (roll(Kind::crack, k_road_cracks)) {
                        const float size = 1.5f + 2.5f * r(Kind::crack, 2);
                        render::Decal d = place(Kind::crack, size, size * (0.6f + 0.4f * r(Kind::crack, 3)),
                                                offset_for(Kind::crack, 0.4 * static_cast<double>(size)),
                                                6.2831853f * r(Kind::crack, 4));
                        d.shape = render::DecalShape::cracks;
                        d.base_color = style.color * 0.35f;
                        d.roughness = std::min(1.0f, style.roughness + 0.15f);
                        d.opacity = 0.6f + 0.3f * r(Kind::crack, 5);
                        d.softness = 0.15f;
                        keep(Kind::crack, d);
                    }
                    if (roll(Kind::patch, k_road_patches)) {
                        const float along = 1.0f + 2.5f * r(Kind::patch, 2), across = 0.8f + 1.8f * r(Kind::patch, 3);
                        render::Decal d = place(Kind::patch, along, across, offset_for(Kind::patch, 0.5 * static_cast<double>(across)),
                                                0.15f * (r(Kind::patch, 4) - 0.5f));
                        d.shape = render::DecalShape::rectangle;
                        // Newer asphalt (darker) or an older, paler fill.
                        d.base_color = style.color * (r(Kind::patch, 5) < 0.6f ? 0.7f : 1.5f);
                        d.roughness = std::clamp(style.roughness + 0.2f * (r(Kind::patch, 6) - 0.5f), 0.0f, 1.0f);
                        d.opacity = 0.85f;
                        d.softness = 0.04f;
                        keep(Kind::patch, d);
                    }
                    if (roll(Kind::pothole, k_road_potholes)) {
                        const float size = 0.5f + 1.1f * r(Kind::pothole, 2);
                        render::Decal d = place(Kind::pothole, size, size * (0.7f + 0.3f * r(Kind::pothole, 3)),
                                                offset_for(Kind::pothole, 0.5 * static_cast<double>(size)),
                                                6.2831853f * r(Kind::pothole, 4));
                        d.shape = render::DecalShape::splat;
                        d.base_color = style.color * 0.6f + Vec3{0.03f, 0.028f, 0.024f}; // (the bed under the asphalt)
                        d.roughness = 0.95f;
                        d.opacity = 1.0f;
                        d.softness = 0.2f;
                        d.depth = 0.06f + 0.12f * r(Kind::pothole, 5);
                        keep(Kind::pothole, d);
                    }
                } else {
                    if (roll(Kind::rut_left, k_trail_ruts)) {
                        // A pair of wheel ruts, a cart's track apart, along the trail.
                        const float length = 3.0f + 5.0f * r(Kind::rut_left, 2);
                        const float width = 0.3f + 0.2f * r(Kind::rut_left, 3);
                        const double apart = std::min(0.75, 0.35 * half);
                        const double middle = offset_for(Kind::rut_left, apart + 0.5 * static_cast<double>(width)) * 0.5;
                        for (const Kind side : {Kind::rut_left, Kind::rut_right}) {
                            const double at = middle + (side == Kind::rut_left ? -apart : apart);
                            render::Decal d = place(side, length, width, at, 0.0f);
                            d.shape = render::DecalShape::disc;
                            d.base_color = Vec3{0.08f, 0.06f, 0.042f};
                            d.roughness = 0.6f;
                            d.opacity = 0.8f;
                            d.softness = 0.6f; // (a soft trough)
                            d.depth = 0.04f + 0.05f * r(Kind::rut_left, 4);
                            keep(side, d);
                        }
                    }
                    if (roll(Kind::mud, k_trail_mud)) {
                        const float size = 0.7f + 1.3f * r(Kind::mud, 2);
                        render::Decal d = place(Kind::mud, size, size * (0.6f + 0.4f * r(Kind::mud, 3)),
                                                offset_for(Kind::mud, 0.5 * static_cast<double>(size)),
                                                6.2831853f * r(Kind::mud, 4));
                        d.shape = render::DecalShape::splat;
                        d.base_color = Vec3{0.05f, 0.04f, 0.03f};
                        d.roughness = 0.25f; // (wet)
                        d.opacity = 0.9f;
                        d.softness = 0.35f;
                        d.depth = 0.05f + 0.07f * r(Kind::mud, 5);
                        keep(Kind::mud, d);
                    }
                }
            }
        }
    }
}

void RoadWear::clear_dent(const PhysicsState::DentMark& d) {
    const double half_length = d.dent.radius * static_cast<double>(std::max(1.0f, d.dent.stretch));
    const double half_width = d.dent.radius;
    const double reach = world::dent_reach(d.dent) + 4.0; // (a decal's half size past its reach)
    const world::CellCoord lo = world::cell_of(DVec3{d.x - reach, 0.0, d.z - reach});
    const world::CellCoord hi = world::cell_of(DVec3{d.x + reach, 0.0, d.z + reach});
    for (i32 z = lo.z; z <= hi.z; ++z) {
        for (i32 x = lo.x; x <= hi.x; ++x) {
            const auto t = m_tiles.find({x, z});
            if (t == m_tiles.end()) continue;
            Tile& tile = t->second;
            bool reached = false;
            for (usize i = 0; i < tile.decals.size(); ++i) {
                const render::Decal& decal = tile.decals[i];
                double du = 0.0, dv = 0.0;
                dent_frame(d.dent, decal.position.x - d.x, decal.position.z - d.z, du, dv);
                const double size = 0.5 * static_cast<double>(std::max(decal.size.x, decal.size.z));
                if (std::sqrt(du * du + dv * dv) <= reach + size) reached = true;
                if (half_width <= size) continue;
                const double a = du / (half_length - size), b = dv / (half_width - size);
                if (a * a + b * b <= 1.0) m_cleared.insert(tile.ids[i]);
            }
            if (reached) tile.key = 0; // (made again: cleared ones left out, the rest fitted to the ground)
        }
    }
}

void RoadWear::update(const world::GroundRecipe& recipe, const world::Terrain& terrain,
                      const world::TerrainChanges& changed, std::span<const PhysicsState::DentMark> dents,
                      bool simulating, u64 runs, u64 scene, const DVec3& camera) {
    follow(recipe);
    // A stop, a new run or scene: the wear whole again.
    if (!simulating || runs != m_runs_seen || scene != m_scene_seen) {
        if (!m_cleared.empty()) {
            m_cleared.clear();
            for (auto& [c, tile] : m_tiles) tile.key = 0;
        }
        m_runs_seen = runs;
        m_scene_seen = scene;
    }
    if (simulating) {
        for (const PhysicsState::DentMark& d : dents) {
            if (d.dent.radius > 0.0) clear_dent(d);
        }
    }
    // Ground changed: its tile's and its neighbours' boxes (a stamp reads past its tile's edge).
    if (changed.all) {
        for (auto& [c, tile] : m_tiles) tile.key = 0;
    } else {
        for (const world::CellCoord c : changed.tiles) {
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) invalidate({c.x + dx, c.z + dz});
            }
        }
    }
    // Far tiles dropped (a tile's width of slack, so one at the edge does not come and go).
    const double drop = k_reach + world::k_cell_size;
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        const double mx = (it->first.x + 0.5) * world::k_cell_size - camera.x;
        const double mz = (it->first.z + 0.5) * world::k_cell_size - camera.z;
        if (mx * mx + mz * mz > drop * drop) {
            if (!it->second.decals.empty()) m_changed.push_back(it->first);
            it = m_tiles.erase(it);
        } else {
            ++it;
        }
    }
    // The tiles near the camera that need making: nearest first, within the budget.
    m_wanted.clear();
    const auto steps = static_cast<i32>(std::ceil(k_reach / world::k_cell_size));
    const world::CellCoord at = world::cell_of(camera);
    for (i32 dz = -steps; dz <= steps; ++dz) {
        for (i32 dx = -steps; dx <= steps; ++dx) {
            const world::CellCoord c{at.x + dx, at.z + dz};
            const double mx = (c.x + 0.5) * world::k_cell_size - camera.x;
            const double mz = (c.z + 0.5) * world::k_cell_size - camera.z;
            const double far = mx * mx + mz * mz;
            if (far > k_reach * k_reach) continue;
            const auto pt = m_path_tiles.find(c);
            const auto t = m_tiles.find(c);
            if (pt == m_path_tiles.end()) {
                // No path here (any more): its wear gone.
                if (t != m_tiles.end()) {
                    if (!t->second.decals.empty()) m_changed.push_back(c);
                    m_tiles.erase(t);
                }
                continue;
            }
            if (t == m_tiles.end() || t->second.key != (mix(pt->second.key ^ m_styles_key) | 1)) m_wanted.emplace_back(far, c);
        }
    }
    if (m_wanted.empty()) return;
    std::sort(m_wanted.begin(), m_wanted.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : (a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x);
    });
    const auto start = std::chrono::steady_clock::now();
    for (const auto& [far, c] : m_wanted) {
        build(c, terrain);
        if (m_loading) continue;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (ms >= k_budget_ms) break; // (at least one a frame)
    }
}

const std::vector<render::Decal>* RoadWear::on(world::CellCoord cell) const {
    const auto t = m_tiles.find(cell);
    return t == m_tiles.end() || t->second.decals.empty() ? nullptr : &t->second.decals;
}

std::vector<world::CellCoord> RoadWear::take_changed() {
    std::vector<world::CellCoord> out = std::move(m_changed);
    m_changed.clear();
    std::sort(out.begin(), out.end(), [](world::CellCoord a, world::CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

RoadWearStats RoadWear::stats() const {
    RoadWearStats s;
    s.tiles = m_tiles.size();
    for (const auto& [c, tile] : m_tiles) s.decals += tile.decals.size();
    s.cleared = m_cleared.size();
    s.built = m_built;
    return s;
}

} // namespace giant::editor
