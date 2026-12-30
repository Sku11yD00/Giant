#include "road_wear.h"

#include "road_scars.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numbers>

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

// Where (dx, dz) lies in a dent's frame: along its length (yaw) and across.
void dent_frame(const world::Dent& dent, double dx, double dz, double& du, double& dv) {
    const double c = std::cos(static_cast<double>(dent.yaw)), s = std::sin(static_cast<double>(dent.yaw));
    du = dx * c + dz * s;
    dv = dz * c - dx * s;
}

// Whether a decal's stamp lies wholly in a dent's bowl (its ellipse): its outline (its corners,
// for a rectangle) all inside.
bool inside_bowl(const PhysicsState::DentMark& d, const render::Decal& decal, double half_length, double half_width) {
    const Vec3 along = rotate(decal.rotation, Vec3{0.5f * decal.size.x, 0.0f, 0.0f});
    const Vec3 across = rotate(decal.rotation, Vec3{0.0f, 0.0f, 0.5f * decal.size.z});
    const bool square = decal.shape == render::DecalShape::rectangle || decal.shape == render::DecalShape::image;
    for (int k = 0; k < 16; ++k) {
        const double angle = static_cast<double>(k) * (std::numbers::pi / 8.0);
        double cu = std::cos(angle), cv = std::sin(angle);
        if (square) { // (on the square's edge, so its corners too)
            const double most = std::max(std::abs(cu), std::abs(cv));
            cu /= most;
            cv /= most;
        }
        const double x = decal.position.x + cu * static_cast<double>(along.x) + cv * static_cast<double>(across.x);
        const double z = decal.position.z + cu * static_cast<double>(along.z) + cv * static_cast<double>(across.z);
        double du = 0.0, dv = 0.0;
        dent_frame(d.dent, x - d.x, z - d.z, du, dv);
        const double a = du / half_length, b = dv / half_width;
        if (a * a + b * b > 1.0) return false;
    }
    return true;
}

// The wear of piece `s` of a path (its slots, a metre each, that `take(m, x, z)` takes: the metre
// along it and where its middle lies), each decal handed to `keep(kind, slot, decal)` with its box
// not fitted to the ground yet (its y 0, 1 m deep).
// Whether `along` lies in one of the [from, to) ranges (in order, none overlapping).
bool in_ranges(const std::vector<std::pair<double, double>>& ranges, double along) {
    const auto it = std::upper_bound(ranges.begin(), ranges.end(), along,
                                     [](double a, const std::pair<double, double>& r) { return a < r.second; });
    return it != ranges.end() && along >= it->first;
}

template <typename Take, typename Keep>
void wear_piece(const world::SurfacedPath& path, const RoadWear::Style& style, usize s, const Take& take, const Keep& keep) {
    const bool road = path.surface == world::PathSurface::road;
    const auto wear = static_cast<double>(style.wear);
    const world::RecipePathSample &a = path.line[s], &b = path.line[s + 1];
    const double span = b.along - a.along;
    if (!(span > 0.0)) return;
    const double dx = (b.x - a.x) / span, dz = (b.z - a.z) / span; // (a metre along)
    const double run_len = std::sqrt(dx * dx + dz * dz);
    if (!(run_len > 0.0)) return;
    const double tx = dx / run_len, tz = dz / run_len; // along
    const float yaw = static_cast<float>(std::atan2(tz, tx));
    // How far its heading turns within 4 m either side of this piece (radians: a straight stamp
    // up to 8 m long strays at most half its length times this from it), and its length.
    double swing = 0.0;
    for (usize k = s; k > 0 && path.line[k].along > a.along - 4.0; --k) {
        const world::RecipePathSample &p = path.line[k - 1], &q = path.line[k];
        swing = std::max(swing, std::abs(std::remainder(std::atan2(q.z - p.z, q.x - p.x) - static_cast<double>(yaw), 2.0 * std::numbers::pi)));
    }
    for (usize k = s + 1; k + 1 < path.line.size() && path.line[k].along < b.along + 4.0; ++k) {
        const world::RecipePathSample &p = path.line[k], &q = path.line[k + 1];
        swing = std::max(swing, std::abs(std::remainder(std::atan2(q.z - p.z, q.x - p.x) - static_cast<double>(yaw), 2.0 * std::numbers::pi)));
    }
    swing = std::min(swing, 1.5);
    const double total = path.line.back().along;
    // One slot a metre of the path, belonging to the tile its middle lies on.
    for (double m = std::ceil(a.along); m < b.along; m += 1.0) {
        const double f = (m - a.along) / span;
        const double mx = a.x + (b.x - a.x) * f, mz = a.z + (b.z - a.z) * f;
        if (!take(m, mx, mz)) continue;
        const double half = 0.5 * static_cast<double>(a.width + (b.width - a.width) * static_cast<float>(f));
        const u64 slot = mix(style.seed ^ static_cast<u64>(static_cast<i64>(m)));
        const auto r = [&](Kind kind, u64 salt) { return unit(slot, static_cast<u64>(kind) * 131 + salt); };
        const auto roll = [&](Kind kind, double rate) {
            return static_cast<double>(unit(slot, static_cast<u64>(kind))) < rate * wear;
        };
        const auto place = [&](Kind kind, float along, float across, double offset, float turn) {
            render::Decal d;
            d.position = {mx - tz * offset, 0.0, mz + tx * offset};
            d.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -(yaw + turn));
            d.size = {along, 1.0f, across};
            d.seed = static_cast<u32>(mix(slot ^ static_cast<u64>(kind)));
            return d;
        };
        // Somewhere across the surface that keeps a stamp reaching `h` from its middle (across
        // the path) wholly on it; none where it does not fit.
        const auto offset_for = [&](Kind kind, double h, double& offset) {
            if (h > half) return false;
            offset = (2.0 * static_cast<double>(unit(slot, static_cast<u64>(kind) * 7 + 1)) - 1.0) * (half - h);
            return true;
        };
        // Whether a stamp reaching `h` along the path from its middle stays between its ends.
        const auto within = [&](double h) { return m - h >= 0.0 && m + h <= total; };
        double offset = 0.0;
        if (road) {
            if (roll(Kind::crack, RoadWear::k_road_cracks)) {
                const float size = 1.5f + 2.5f * r(Kind::crack, 2);
                // (Turned any way: its stamp reaches half its size; less across it, a little.)
                const double h = 0.5 * static_cast<double>(size);
                if (within(h) && offset_for(Kind::crack, h * (1.0 + swing), offset)) {
                    render::Decal d = place(Kind::crack, size, size * (0.6f + 0.4f * r(Kind::crack, 3)), offset,
                                            6.2831853f * r(Kind::crack, 4));
                    d.shape = render::DecalShape::cracks;
                    d.base_color = style.color * 0.35f;
                    d.roughness = std::min(1.0f, style.roughness + 0.15f);
                    d.opacity = 0.6f + 0.3f * r(Kind::crack, 5);
                    d.softness = 0.15f;
                    keep(Kind::crack, slot, d);
                }
            }
            if (roll(Kind::patch, RoadWear::k_road_patches)) {
                const float along = 1.0f + 2.5f * r(Kind::patch, 2), across = 0.8f + 1.8f * r(Kind::patch, 3);
                const float turn = 0.15f * (r(Kind::patch, 4) - 0.5f);
                // (A rectangle turned a little: its corners reach further across.)
                const double reach = 0.5 * (static_cast<double>(across) * std::cos(static_cast<double>(turn)) +
                                            static_cast<double>(along) * std::abs(std::sin(static_cast<double>(turn))));
                const double h = 0.5 * static_cast<double>(along);
                if (within(h) && offset_for(Kind::patch, reach + h * swing, offset)) {
                    render::Decal d = place(Kind::patch, along, across, offset, turn);
                    d.shape = render::DecalShape::rectangle;
                    // Newer asphalt (darker) or an older, paler fill.
                    d.base_color = style.color * (r(Kind::patch, 5) < 0.6f ? 0.7f : 1.5f);
                    d.roughness = std::clamp(style.roughness + 0.2f * (r(Kind::patch, 6) - 0.5f), 0.0f, 1.0f);
                    d.opacity = 0.85f;
                    d.softness = 0.04f;
                    keep(Kind::patch, slot, d);
                }
            }
            if (roll(Kind::pothole, RoadWear::k_road_potholes)) {
                const float size = 0.5f + 1.1f * r(Kind::pothole, 2);
                const double h = 0.5 * static_cast<double>(size);
                if (within(h) && offset_for(Kind::pothole, h * (1.0 + swing), offset)) {
                    render::Decal d = place(Kind::pothole, size, size * (0.7f + 0.3f * r(Kind::pothole, 3)), offset,
                                            6.2831853f * r(Kind::pothole, 4));
                    d.shape = render::DecalShape::splat;
                    d.base_color = style.color * 0.6f + Vec3{0.03f, 0.028f, 0.024f}; // (the bed under the asphalt)
                    d.roughness = 0.95f;
                    d.opacity = 1.0f;
                    d.softness = 0.2f;
                    d.depth = 0.06f + 0.12f * r(Kind::pothole, 5);
                    keep(Kind::pothole, slot, d);
                }
            }
        } else {
            if (roll(Kind::rut_left, RoadWear::k_trail_ruts)) {
                // A pair of wheel ruts, a cart's track apart, along the trail; shorter on a bend,
                // so their ends stay on it (a straight length L strays at most L / 2 times the swing).
                const float width = 0.3f + 0.2f * r(Kind::rut_left, 3);
                const double apart = std::min(0.75, 0.35 * half);
                const double edge = apart + 0.5 * static_cast<double>(width);
                double length = 3.0 + 5.0 * static_cast<double>(r(Kind::rut_left, 2));
                const double spare = half - edge;
                if (swing > 0.0 && spare > 0.0) length = std::min(length, spare / swing); // (strays half the spare at most)
                const double stray = 0.5 * length * swing;
                if (length >= 1.5 && within(0.5 * length) && offset_for(Kind::rut_left, edge + stray, offset)) {
                    for (const Kind side : {Kind::rut_left, Kind::rut_right}) {
                        const double at = offset + (side == Kind::rut_left ? -apart : apart);
                        render::Decal d = place(side, static_cast<float>(length), width, at, 0.0f);
                        d.shape = render::DecalShape::disc;
                        d.base_color = Vec3{0.08f, 0.06f, 0.042f};
                        d.roughness = 0.6f;
                        d.opacity = 0.8f;
                        d.softness = 0.6f; // (a soft trough)
                        d.depth = 0.04f + 0.05f * r(Kind::rut_left, 4);
                        keep(side, slot, d);
                    }
                }
            }
            if (roll(Kind::mud, RoadWear::k_trail_mud)) {
                const float size = 0.7f + 1.3f * r(Kind::mud, 2);
                const double h = 0.5 * static_cast<double>(size);
                if (within(h) && offset_for(Kind::mud, h * (1.0 + swing), offset)) {
                    render::Decal d = place(Kind::mud, size, size * (0.6f + 0.4f * r(Kind::mud, 3)), offset,
                                            6.2831853f * r(Kind::mud, 4));
                    d.shape = render::DecalShape::splat;
                    d.base_color = Vec3{0.05f, 0.04f, 0.03f};
                    d.roughness = 0.25f; // (wet)
                    d.opacity = 0.9f;
                    d.softness = 0.35f;
                    d.depth = 0.05f + 0.07f * r(Kind::mud, 5);
                    keep(Kind::mud, slot, d);
                }
            }
        }
        // Its pictures (scanned cracks, potholes, stains, tyre marks): each kind by its own roll.
        for (usize i = 0; i < style.pictures.size(); ++i) {
            const world::WearPicture& w = style.pictures[i];
            const Kind kind = static_cast<Kind>(16 + i);
            if (!roll(kind, 1.0 / static_cast<double>(std::max(w.every, 1.0f)))) continue;
            const float along = w.size * (1.0f - w.spread * r(kind, 2));
            const float across = along * w.aspect;
            const float turn = 6.2831853f * w.turn * (r(kind, 4) - 0.5f);
            // (Turned: its corners reach further across and along.)
            const double c = std::abs(std::cos(static_cast<double>(turn))), sn = std::abs(std::sin(static_cast<double>(turn)));
            const double h_across = 0.5 * (static_cast<double>(across) * c + static_cast<double>(along) * sn);
            const double h_along = 0.5 * (static_cast<double>(along) * c + static_cast<double>(across) * sn);
            if (!within(h_along) || !offset_for(kind, h_across + h_along * swing, offset)) continue;
            render::Decal d = place(kind, along, across, offset, turn);
            d.shape = render::DecalShape::image;
            d.seed = static_cast<u32>(i);
            d.color_map = i < style.picture_ids.size() ? style.picture_ids[i] : render::k_no_texture;
            d.base_color = w.color;
            d.roughness = w.roughness;
            d.opacity = w.opacity;
            d.softness = 0.05f;
            d.depth = w.depth;
            d.height_surface = w.height_surface;
            keep(kind, slot, d);
        }
    }
}


} // namespace

void RoadWear::style_of(const world::RecipeStep& s, Style& st, u64 bake_key, const Vec3& tint) {
    st.wear = s.wear;
    st.color = {s.road_color.x * tint.x, s.road_color.y * tint.y, s.road_color.z * tint.z};
    st.roughness = s.road_roughness;
    // Where it starts and which way it first goes (two roads branching from one point wear
    // apart), and where it ends (two paths sharing their first points wear apart too).
    st.seed = mix(bits_of(s.path[0].x) ^ mix(bits_of(s.path[0].z) ^ mix(bits_of(s.path[1].x) ^ mix(bits_of(s.path[1].z)))));
    st.seed = mix(st.seed ^ bits_of(s.path.back().x) ^ mix(bits_of(s.path.back().z) + s.path.size()));
    st.key = mix(st.seed ^ mix(bits_of(st.wear) ^ (bits_of(st.roughness) << 32))) ^
             mix(bits_of(st.color.x) ^ (bits_of(st.color.y) << 21) ^ (bits_of(st.color.z) << 42)) ^ bake_key;
    if (!(st.pictures == s.wear_pictures) || (st.pictures.empty() && st.pictures_key != 0)) {
        st.pictures = s.wear_pictures;
        st.picture_ids.clear();
        st.pictures_key = 0;
        for (const world::WearPicture& w : st.pictures) {
            u64 k = mix(bits_of(w.size) ^ (bits_of(w.aspect) << 32)) ^ mix(bits_of(w.spread) ^ (bits_of(w.every) << 32)) ^
                    mix(bits_of(w.turn) ^ (bits_of(w.depth) << 32)) ^ mix(bits_of(w.height_surface) ^ (bits_of(w.roughness) << 32)) ^
                    mix(bits_of(w.opacity) ^ (bits_of(w.color.x) << 11) ^ (bits_of(w.color.y) << 22) ^ (bits_of(w.color.z) << 31));
            for (const std::string* path : {&w.maps.base_color, &w.maps.normal, &w.maps.roughness_metal, &w.maps.roughness,
                                            &w.maps.opacity, &w.height_map}) {
                k = mix(k ^ std::hash<std::string>{}(*path));
            }
            st.pictures_key = mix(st.pictures_key ^ k);
        }
    }
    st.key = mix(st.key ^ st.pictures_key);
}

namespace {

// Whether two bakes draw the same wear (their stretches and decals; their items are the scatter's).
bool same_wear_bake(const world::BakedStretches& a, const world::BakedStretches& b) {
    if (a.shares(b)) return true;
    if (a.size() != b.size()) return false;
    for (usize k = 0; k < a.size(); ++k) {
        if (a[k].from != b[k].from || a[k].to != b[k].to || a[k].decals != b[k].decals) return false;
    }
    return true;
}

} // namespace

void RoadWear::follow(const world::GroundRecipe& recipe) {
    if (!world::same_surfaced_paths(m_paths, recipe)) {
        const world::PathsChange change = world::follow_surfaced_paths(m_paths, recipe);
        (void)world::follow_path_tiles(m_path_tiles, m_paths, change, world::k_cell_size);
    }
    // The styles (cheap: a few numbers a path, no allocation once sized), in surfaced_paths'
    // order (it keeps every step surfaced_step does); the bakes compared (no allocation when
    // alike) and their decals binned by cell again when one changed.
    const bool sized = m_styles.size() == m_paths.size() && m_bakes.size() == m_paths.size();
    m_styles.resize(m_paths.size());
    m_bakes.resize(m_paths.size());
    m_bake_keys.resize(m_paths.size(), 0);
    bool baked_changed = !sized;
    usize k = 0;
    for (const world::RecipeStep& s : recipe.steps) {
        if (!surfaced_step(s) || k >= m_styles.size()) continue;
        if (same_wear_bake(m_bakes[k], s.baked)) {
            // (Alike but another list, say a copy: shared from now on, so the next frames compare a
            // pointer, not every decal.)
            if (!m_bakes[k].shares(s.baked)) m_bakes[k] = s.baked;
        } else {
            m_bakes[k] = s.baked;
            u64 key = 0;
            m_styles[k].baked.clear();
            for (const world::BakedStretch& b : s.baked) {
                key = mix(key ^ bits_of(b.from) ^ mix(bits_of(b.to)));
                m_styles[k].baked.emplace_back(b.from, b.to);
            }
            m_bake_keys[k] = key;
            baked_changed = true;
        }
        style_of(s, m_styles[k], m_bake_keys[k], k < m_tints.size() ? m_tints[k] : Vec3{1.0f, 1.0f, 1.0f});
        // Its pictures' places in the table (each kind once, whichever paths use it).
        Style& st = m_styles[k];
        if (st.picture_ids.size() != st.pictures.size()) {
            st.picture_ids.clear();
            for (const world::WearPicture& w : st.pictures) {
                auto at = std::find(m_pictures.begin(), m_pictures.end(), w);
                if (at == m_pictures.end()) {
                    m_pictures.push_back(w);
                    at = m_pictures.end() - 1;
                }
                st.picture_ids.push_back(static_cast<u32>(at - m_pictures.begin()));
            }
            baked_changed = true; // (its baked picture decals name them by index)
        }
        ++k;
    }
    if (!baked_changed) return;
    m_baked_cells.clear();
    for (usize p = 0; p < m_bakes.size(); ++p) {
        for (usize b = 0; b < m_bakes[p].size(); ++b) {
            const std::vector<world::BakedDecal>& decals = m_bakes[p][b].decals;
            for (usize i = 0; i < decals.size(); ++i) {
                render::Decal d = decal_of(decals[i]);
                if (d.shape == render::DecalShape::image) {
                    // (Its picture by index among the path's now; none any more: not drawn.)
                    if (p >= m_styles.size() || d.seed >= m_styles[p].picture_ids.size()) continue;
                    d.color_map = m_styles[p].picture_ids[d.seed];
                    d.height_surface = m_styles[p].pictures[d.seed].height_surface;
                }
                BakedCell& cell = m_baked_cells[world::cell_of(d.position)];
                // (Its id from the decal itself, not where it is listed: a stretch baked before it
                // or a decal crushed out of the list leaves the others' ids, so what a dent cleared
                // this run stays the same decals.)
                const world::BakedDecal& bd = decals[i];
                const u64 id = mix(0xBA4ED0000000000ull ^ bits_of(bd.x) ^ mix(bits_of(bd.z) ^ mix(bits_of(bd.yaw) ^ bd.seed)) ^
                                   (static_cast<u64>(bd.shape) << 61));
                cell.decals.push_back(d);
                cell.ids.push_back(id);
                cell.key = mix(cell.key ^ id ^ mix(bits_of(decals[i].x) ^ (bits_of(decals[i].z) << 1)) ^
                               mix(bits_of(decals[i].yaw) ^ (static_cast<u64>(decals[i].seed) << 32)));
            }
        }
    }
    // (A decal's look in the cell's key too: a bake edited in place shows.)
    for (auto& [c, cell] : m_baked_cells) {
        for (const render::Decal& d : cell.decals) {
            cell.key = mix(cell.key ^ bits_of(d.size.x) ^ (bits_of(d.size.z) << 32) ^ bits_of(d.opacity) ^
                           (bits_of(d.base_color.x) << 7) ^ (bits_of(d.base_color.y) << 19) ^ (bits_of(d.base_color.z) << 29) ^
                           (bits_of(d.roughness) << 3) ^ (bits_of(d.softness) << 11) ^ (bits_of(d.depth) << 23) ^
                           static_cast<u64>(d.shape) ^ (static_cast<u64>(d.color_map) << 40));
        }
    }
}

render::Decal RoadWear::decal_of(const world::BakedDecal& b) {
    render::Decal d;
    d.position = {b.x, 0.0, b.z};
    d.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, -b.yaw);
    d.size = {b.along, 1.0f, b.across};
    d.shape = static_cast<render::DecalShape>(b.shape);
    d.base_color = b.color;
    d.opacity = b.opacity;
    d.roughness = b.roughness;
    d.softness = b.softness;
    d.depth = b.depth;
    d.seed = b.seed;
    return d;
}

bool RoadWear::in_bowl(const PhysicsState::DentMark& dent, const render::Decal& d) {
    const double half_length = dent.dent.radius * static_cast<double>(std::max(1.0f, dent.dent.stretch));
    const double ex = d.position.x - dent.x, ez = d.position.z - dent.z;
    return ex * ex + ez * ez <= half_length * half_length && inside_bowl(dent, d, half_length, dent.dent.radius);
}

world::BakedDecal RoadWear::baked_of(const render::Decal& d) {
    world::BakedDecal b;
    b.x = d.position.x;
    b.z = d.position.z;
    // (Turned -yaw about up: +x goes to (cos yaw, 0, sin yaw).)
    const Vec3 x = rotate(d.rotation, Vec3{1.0f, 0.0f, 0.0f});
    b.yaw = std::atan2(x.z, x.x);
    b.along = d.size.x;
    b.across = d.size.z;
    b.shape = static_cast<u32>(d.shape);
    b.color = d.base_color;
    b.opacity = d.opacity;
    b.roughness = d.roughness;
    b.softness = d.softness;
    b.depth = d.depth;
    b.seed = d.seed;
    return b;
}

Vec3 RoadWear::tint_of(const world::GroundRecipe& recipe, usize step) const {
    usize k = 0;
    for (usize i = 0; i < recipe.steps.size() && i <= step; ++i) {
        if (!surfaced_step(recipe.steps[i])) continue;
        if (i == step) return k < m_tints.size() ? m_tints[k] : Vec3{1.0f, 1.0f, 1.0f};
        ++k;
    }
    return {1.0f, 1.0f, 1.0f};
}

bool RoadWear::tint_known(const world::GroundRecipe& recipe, usize step) const {
    usize k = 0;
    for (usize i = 0; i < recipe.steps.size() && i <= step; ++i) {
        if (!surfaced_step(recipe.steps[i])) continue;
        if (i == step) return k >= m_tints_known.size() || m_tints_known[k] != 0;
        ++k;
    }
    return true;
}

std::vector<world::BakedDecal> RoadWear::bake(const world::RecipeStep& step, double from, double to, const Vec3& tint) {
    std::vector<world::BakedDecal> out;
    if (!surfaced_step(step) || !(step.wear > 0.0f)) return out;
    world::GroundRecipe one;
    one.steps.push_back(step);
    one.steps.back().baked.clear(); // (only its look and line are read)
    const std::vector<world::SurfacedPath> paths = world::surfaced_paths(one);
    if (paths.empty()) return out;
    Style style;
    style_of(step, style, 0, tint);
    const auto take = [&](double m, double, double) { return m >= from && m < to; };
    const auto keep = [&](Kind, u64, const render::Decal& d) { out.push_back(baked_of(d)); };
    for (usize s = 0; s + 1 < paths[0].line.size(); ++s) {
        if (paths[0].line[s + 1].along <= from || paths[0].line[s].along >= to) continue;
        wear_piece(paths[0], style, s, take, keep);
    }
    return out;
}

u64 RoadWear::key_of(const world::PathTile& tile) const {
    u64 key = tile.key;
    for (const world::PathRun& run : tile.runs) {
        if (run.path >= m_paths.size() || run.path >= m_styles.size()) continue;
        const std::vector<world::RecipePathSample>& line = m_paths[run.path].line;
        // (Its slots count metres from the path's start: a change upstream moves them.)
        const double along = run.first < line.size() ? line[run.first].along : 0.0;
        key = mix(key ^ m_styles[run.path].key ^ (bits_of(along) * 0x9e3779b97f4a7c15ull) ^ run.path);
    }
    return key | 1;
}

u64 RoadWear::tile_key(world::CellCoord cell) const {
    const auto pt = m_path_tiles.find(cell);
    u64 key = pt != m_path_tiles.end() ? key_of(pt->second) : 1;
    const auto b = m_baked_cells.find(cell);
    if (b != m_baked_cells.end()) key = mix(key ^ b->second.key ^ 0xBA4EDull);
    return key | 1;
}

bool RoadWear::has_wear(world::CellCoord cell) const {
    return m_path_tiles.find(cell) != m_path_tiles.end() || m_baked_cells.find(cell) != m_baked_cells.end();
}

void RoadWear::invalidate(world::CellCoord cell) {
    const auto t = m_tiles.find(cell);
    if (t != m_tiles.end()) t->second.key = 0;
}


void RoadWear::lay_piece(const world::Terrain& terrain, u32 path_index, usize s) {
    const world::CellCoord cell = m_making.cell;
    const double cx0 = cell.x * world::k_cell_size, cz0 = cell.z * world::k_cell_size;
    const double cx1 = cx0 + world::k_cell_size, cz1 = cz0 + world::k_cell_size;
    const Style& style = m_styles[path_index];
    // (Its slots on the tile, but for those its baked stretches hold: theirs stand there instead.)
    const auto take = [&](double m, double mx, double mz) {
        return mx >= cx0 && mx < cx1 && mz >= cz0 && mz < cz1 && (style.baked.empty() || !in_ranges(style.baked, m));
    };
    const auto keep = [&](Kind kind, u64 slot, const render::Decal& d) {
        lay(terrain, mix(slot ^ (static_cast<u64>(kind) << 56)), d);
    };
    wear_piece(m_paths[path_index], style, s, take, keep);
}

void RoadWear::lay(const world::Terrain& terrain, u64 id, render::Decal d) {
    if (m_cleared.count(id) != 0) return;
    // (Pressed into the ground by a dent this run: gone, even on a tile made since.)
    for (const PhysicsState::DentMark& dent : m_tile_dents) {
        if (in_bowl(dent, d)) {
            m_cleared.insert(id);
            return;
        }
    }
    const std::optional<double> floor = terrain.height_at(d.position.x, d.position.z);
    if (!floor) return; // (no ground: none)
    fit_decal_box(terrain, d, *floor, 0.5, 0.3);
    d.reach = k_decal_reach;
    m_making.decals.push_back(d);
    m_making.ids.push_back(id);
}

bool RoadWear::make(const world::Terrain& terrain, std::chrono::steady_clock::time_point deadline) {
    const auto pt = m_path_tiles.find(m_making.cell);
    static const std::vector<world::PathRun> k_none;
    const std::vector<world::PathRun>& runs = pt != m_path_tiles.end() ? pt->second.runs : k_none;
    for (; m_making.run < runs.size(); ++m_making.run, m_making.piece = 0) {
        const world::PathRun& run = runs[m_making.run];
        if (run.path >= m_paths.size() || run.path >= m_styles.size() || !(m_styles[run.path].wear > 0.0f)) continue;
        const usize pieces = m_paths[run.path].line.size();
        if (m_making.piece < run.first) m_making.piece = run.first;
        for (; m_making.piece <= run.last && m_making.piece + 1 < pieces; ++m_making.piece) {
            if (std::chrono::steady_clock::now() >= deadline) return false; // (on next frame from here)
            lay_piece(terrain, run.path, m_making.piece);
        }
    }
    // Then the baked decals whose middles lie on it, within the budget too (a cell crossed by
    // several winding baked paths holds hundreds).
    if (const auto b = m_baked_cells.find(m_making.cell); b != m_baked_cells.end()) {
        for (; m_making.baked < b->second.decals.size(); ++m_making.baked) {
            if ((m_making.baked & 31u) == 0 && std::chrono::steady_clock::now() >= deadline) return false;
            lay(terrain, b->second.ids[m_making.baked], b->second.decals[m_making.baked]);
        }
    }
    return true;
}

namespace {
bool same_decal(const render::Decal& a, const render::Decal& b) {
    return a.position == b.position && a.rotation == b.rotation && a.size == b.size && a.base_color == b.base_color &&
           a.opacity == b.opacity && a.roughness == b.roughness && a.shape == b.shape && a.softness == b.softness &&
           a.seed == b.seed && a.depth == b.depth && a.color_map == b.color_map && a.height_surface == b.height_surface &&
           a.reach == b.reach;
}
} // namespace

void RoadWear::finish_making() {
    Tile& tile = m_tiles[m_making.cell];
    tile.key = m_making.key;
    const bool same = tile.decals.size() == m_making.decals.size() &&
                      std::equal(tile.decals.begin(), tile.decals.end(), m_making.decals.begin(), same_decal);
    tile.decals.swap(m_making.decals);
    tile.ids.swap(m_making.ids);
    if (!same) {
        m_changed.push_back(m_making.cell);
        ++m_cells_now;
    }
    ++m_built;
    m_making.active = false;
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
                const double size = 0.5 * std::sqrt(static_cast<double>(decal.size.x * decal.size.x + decal.size.z * decal.size.z));
                if (std::sqrt(du * du + dv * dv) <= reach + size) reached = true;
                if (std::sqrt(du * du + dv * dv) <= half_length && inside_bowl(d, decal, half_length, half_width)) {
                    m_cleared.insert(tile.ids[i]);
                }
            }
            if (reached) tile.key = 0; // (made again: cleared ones left out, the rest fitted to the ground)
        }
    }
    // A tile in the making there: its decals so far looked at too, then made afresh.
    if (m_making.active && m_making.cell.x >= lo.x && m_making.cell.x <= hi.x && m_making.cell.z >= lo.z &&
        m_making.cell.z <= hi.z) {
        for (usize i = 0; i < m_making.decals.size(); ++i) {
            if (inside_bowl(d, m_making.decals[i], half_length, half_width)) m_cleared.insert(m_making.ids[i]);
        }
        m_making.active = false;
    }
}

void RoadWear::update(const world::GroundRecipe& recipe, const world::Terrain& terrain,
                      const world::TerrainChanges& changed, std::span<const PhysicsState::DentMark> dents,
                      bool simulating, u64 runs, u64 scene, const DVec3& camera) {
    follow(recipe);
    m_cells_now = 0;
    // A stop, a new run or scene: the wear whole again.
    if (!simulating || runs != m_runs_seen || scene != m_scene_seen) {
        m_dents.clear();
        if (!m_cleared.empty()) {
            m_cleared.clear();
            for (auto& [c, tile] : m_tiles) tile.key = 0;
            m_making.active = false;
        }
        m_runs_seen = runs;
        m_scene_seen = scene;
    }
    if (simulating) {
        for (const PhysicsState::DentMark& d : dents) {
            if (!(d.dent.radius > 0.0)) continue;
            clear_dent(d);
            if (m_dents.size() >= k_kept_dents) m_dents.erase(m_dents.begin());
            m_dents.push_back(d);
        }
    }
    // Ground changed: its tile's and its neighbours' boxes (a stamp reads past its tile's edge;
    // a tile whose decals come out the same is not drawn anew).
    if (changed.all) {
        for (auto& [c, tile] : m_tiles) tile.key = 0;
        m_making.active = false;
    } else {
        for (const world::CellCoord c : changed.tiles) {
            for (i32 dz = -1; dz <= 1; ++dz) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    invalidate({c.x + dx, c.z + dz});
                    if (m_making.active && m_making.cell == world::CellCoord{c.x + dx, c.z + dz}) m_making.active = false;
                }
            }
        }
    }
    // Tiles dropped: past the reach and a tile's width more (so one at the edge does not come
    // and go), or past the reach and out of date (no path there now, or to be made again).
    const double drop = k_reach + world::k_cell_size;
    for (auto it = m_tiles.begin(); it != m_tiles.end();) {
        const double mx = (it->first.x + 0.5) * world::k_cell_size - camera.x;
        const double mz = (it->first.z + 0.5) * world::k_cell_size - camera.z;
        const double far = mx * mx + mz * mz;
        bool gone = far > drop * drop;
        if (!gone && far > k_reach * k_reach) gone = !has_wear(it->first) || it->second.key != tile_key(it->first);
        if (gone && !it->second.decals.empty()) {
            // (Drawn anew without it: counted with the cells a frame, the rest left for later.)
            if (!m_loading && m_cells_now >= k_cells_a_frame) gone = false;
            if (gone) {
                m_changed.push_back(it->first);
                ++m_cells_now;
            }
        }
        if (gone) {
            it = m_tiles.erase(it);
        } else {
            ++it;
        }
    }
    // The tiles near the camera that need making: nearest first, within the budget.
    m_wanted.clear();
    const auto steps = static_cast<i32>(std::ceil(k_reach / world::k_cell_size));
    const world::CellCoord at = world::cell_of(camera);
    bool making_wanted = false;
    for (i32 dz = -steps; dz <= steps; ++dz) {
        for (i32 dx = -steps; dx <= steps; ++dx) {
            const world::CellCoord c{at.x + dx, at.z + dz};
            const double mx = (c.x + 0.5) * world::k_cell_size - camera.x;
            const double mz = (c.z + 0.5) * world::k_cell_size - camera.z;
            const double far = mx * mx + mz * mz;
            if (far > k_reach * k_reach) continue;
            const auto t = m_tiles.find(c);
            if (!has_wear(c)) {
                // No path here (any more): its wear gone.
                if (t != m_tiles.end()) {
                    if (t->second.decals.empty()) {
                        m_tiles.erase(t);
                    } else if (m_loading || m_cells_now < k_cells_a_frame) {
                        m_changed.push_back(c);
                        ++m_cells_now;
                        m_tiles.erase(t);
                    }
                }
                continue;
            }
            const u64 key = tile_key(c);
            if (t != m_tiles.end() && t->second.key == key) continue;
            if (m_making.active && m_making.cell == c) {
                if (m_making.key == key) {
                    making_wanted = true; // (it goes on first)
                    continue;
                }
                m_making.active = false; // (out of date: made afresh)
            }
            m_wanted.emplace_back(far, c);
        }
    }
    if (m_making.active && !making_wanted) m_making.active = false; // (out of reach)
    if (!m_making.active && m_wanted.empty()) return;
    std::sort(m_wanted.begin(), m_wanted.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : (a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x);
    });
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = m_loading ? std::chrono::steady_clock::time_point::max()
                                    : start + std::chrono::microseconds(static_cast<i64>(k_budget_ms * 1000.0));
    usize next = 0;
    while (true) {
        if (!m_loading && m_cells_now >= k_cells_a_frame) break;
        if (!m_making.active) {
            if (next >= m_wanted.size()) break;
            const world::CellCoord c = m_wanted[next++].second;
            m_making.active = true;
            m_making.cell = c;
            m_making.key = tile_key(c);
            m_making.run = m_making.piece = m_making.baked = 0;
            m_making.decals.clear();
            m_making.ids.clear();
            // The run's dents whose bowls may hold some of its wear.
            m_tile_dents.clear();
            // (A decal's middle lies up to the widest path's half width out of its tile, its stamp
            // 4 m past that.)
            double margin = 4.0;
            for (const world::SurfacedPath& p : m_paths) margin = std::max(margin, p.reach + 4.0);
            const double x0 = c.x * world::k_cell_size - margin, z0 = c.z * world::k_cell_size - margin;
            const double x1 = x0 + world::k_cell_size + 2.0 * margin, z1 = z0 + world::k_cell_size + 2.0 * margin;
            for (const PhysicsState::DentMark& d : m_dents) {
                const double r = d.dent.radius * static_cast<double>(std::max(1.0f, d.dent.stretch));
                if (d.x + r >= x0 && d.x - r <= x1 && d.z + r >= z0 && d.z - r <= z1) m_tile_dents.push_back(d);
            }
        }
        if (!make(terrain, deadline)) break;
        finish_making();
        if (!m_loading && std::chrono::steady_clock::now() >= deadline) break;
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
