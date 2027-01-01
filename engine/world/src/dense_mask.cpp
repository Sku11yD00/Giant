#include "giant/world/dense_mask.h"

#include "giant/world/water.h"
#include "scatter_internal.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iterator>
#include <limits>
#include <tuple>

namespace giant::world {

using scatter_detail::Box;
using scatter_detail::DabsNear;
using scatter_detail::inside_outline;

bool has_water(std::span<const Water> water) {
    return std::any_of(water.begin(), water.end(), [](const Water& w) { return w.visible; });
}

bool dense_layer_masked(const ScatterLayer& l, bool water, bool paths) {
    return l.dense && (l.area.has_value() || l.outline.size() >= 3 || !l.erase.empty() || (l.keep_out_of_water && water) ||
                       (l.keep_off_paths && paths));
}

bool dense_layer_mask_drawn(const ScatterLayer& l, bool water, bool paths) {
    return l.visible && !l.items.empty() && dense_layer_masked(l, water, paths);
}

namespace {

// Whether two bodies hold water in the same places at the same heights (not their looks).
bool same_water_shape(const Water& a, const Water& b) {
    return a.kind == b.kind && a.level == b.level && a.tide == b.tide && a.visible == b.visible && a.outline == b.outline && a.path == b.path;
}

bool keeps_dry(std::span<const DenseMaskRule> rules) {
    return std::any_of(rules.begin(), rules.end(), [](const DenseMaskRule& r) { return r.keep_out_of_water; });
}

bool keeps_bare(std::span<const DenseMaskRule> rules) {
    return std::any_of(rules.begin(), rules.end(), [](const DenseMaskRule& r) { return r.keep_off_paths; });
}

usize visible_count(std::span<const Water> water) {
    return static_cast<usize>(std::count_if(water.begin(), water.end(), [](const Water& w) { return w.visible; }));
}

// Whether the rule is the layer's (its bit aside).
bool same_rule(const DenseMaskRule& r, const ScatterLayer& l) {
    const bool outlined = l.outline.size() >= 3;
    return r.area == l.area && r.keep_out_of_water == l.keep_out_of_water && r.keep_off_paths == l.keep_off_paths &&
           r.erase == l.erase && (outlined ? r.outline == l.outline : r.outline.empty());
}

// The water a mask keeps out of: the same as `mask`'s (by shape and level), or not.
bool same_water(std::span<const Water> held, std::span<const Water> water) {
    if (visible_count(water) != held.size()) return false;
    usize w = 0;
    for (const Water& body : water) {
        if (body.visible && !same_water_shape(body, held[w++])) return false;
    }
    return true;
}

} // namespace

ScatterArea water_area(const Water& w) {
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    if (!water_bounds(w, x0, z0, x1, z1)) return {-1e300, -1e300, 1e300, 1e300};
    return {x0, z0, x1, z1};
}

bool DenseMaskBits::update(std::span<const ScatterLayer> layers, bool water, bool paths) {
    bool changed = false;
    // Those no longer drawn masked let their bits go (held).
    for (usize k = 0; k < m_bits.size();) {
        const std::string& name = m_bits[k].first;
        const auto it = std::find_if(layers.begin(), layers.end(), [&](const ScatterLayer& l) { return l.name == name; });
        if (it != layers.end() && dense_layer_mask_drawn(*it, water, paths)) {
            ++k;
            continue;
        }
        m_held |= 1u << m_bits[k].second;
        m_bits.erase(m_bits.begin() + static_cast<std::ptrdiff_t>(k));
        changed = true;
    }
    // New ones take the lowest bit free.
    for (const ScatterLayer& l : layers) {
        if (!dense_layer_mask_drawn(l, water, paths) || bit_of(l.name) >= 0) continue;
        u32 used = m_held;
        for (const auto& [name, bit] : m_bits) used |= 1u << bit;
        const auto bit = static_cast<u32>(std::countr_one(used));
        if (bit >= k_max_dense_masks) break;
        m_bits.emplace_back(l.name, bit);
        changed = true;
    }
    return changed;
}

i32 DenseMaskBits::bit_of(std::string_view layer) const {
    for (const auto& [name, bit] : m_bits) {
        if (name == layer) return static_cast<i32>(bit);
    }
    return -1;
}

DenseMask dense_mask(std::span<const ScatterLayer> layers, std::span<const Water> water, const DenseMaskBits& bits,
                     std::span<const SurfacedPath> paths) {
    DenseMask out;
    const bool wet = has_water(water);
    const bool pathed = !paths.empty();
    for (const ScatterLayer& l : layers) {
        if (!dense_layer_mask_drawn(l, wet, pathed)) continue;
        const i32 bit = bits.bit_of(l.name);
        if (bit < 0) continue;
        DenseMaskRule r;
        r.bit = static_cast<u32>(bit);
        r.area = l.area;
        if (l.outline.size() >= 3) r.outline = l.outline;
        r.erase = l.erase;
        r.keep_out_of_water = l.keep_out_of_water;
        r.keep_off_paths = l.keep_off_paths;
        out.rules.push_back(std::move(r));
    }
    if (pathed && keeps_bare(out.rules)) {
        out.paths_held = std::make_shared<const std::vector<SurfacedPath>>(paths.begin(), paths.end());
    }
    if (wet && keeps_dry(out.rules)) {
        auto held = std::make_shared<std::vector<Water>>();
        for (const Water& w : water) {
            if (w.visible) held->push_back(w);
        }
        out.water_held = std::move(held);
    }
    return out;
}

DenseMask dense_mask(std::span<const ScatterLayer> layers, std::span<const Water> water,
                     std::span<const SurfacedPath> paths) {
    DenseMaskBits bits;
    bits.update(layers, has_water(water), !paths.empty());
    return dense_mask(layers, water, bits, paths);
}

namespace {

// Walks the layers as dense_mask(layers, water, bits) takes them beside `mask`'s rules: `same` for
// each pair (false stops), false when they are not as many. `dry`: some rule keeps out of water;
// `bare`: some rule keeps off paths, and there are some.
template <typename Same>
bool walk_rules(const DenseMask& mask, std::span<const ScatterLayer> layers, std::span<const Water> water,
                std::span<const SurfacedPath> paths, const DenseMaskBits& bits, bool& dry, bool& bare, Same&& same) {
    usize k = 0;
    dry = false;
    bare = false;
    const bool wet = has_water(water);
    const bool pathed = !paths.empty();
    for (const ScatterLayer& l : layers) {
        if (!dense_layer_mask_drawn(l, wet, pathed)) continue;
        const i32 bit = bits.bit_of(l.name);
        if (bit < 0) continue;
        if (k >= mask.rules.size()) return false;
        const DenseMaskRule& r = mask.rules[k++];
        if (r.bit != static_cast<u32>(bit) || !same(r, l)) return false;
        dry = dry || l.keep_out_of_water;
        bare = bare || l.keep_off_paths;
    }
    dry = dry && wet;
    bare = bare && pathed;
    return k == mask.rules.size();
}

} // namespace

bool same_dense_mask(const DenseMask& mask, std::span<const ScatterLayer> layers, std::span<const Water> water,
                     const DenseMaskBits& bits, std::span<const SurfacedPath> paths) {
    bool dry = false, bare = false;
    if (!walk_rules(mask, layers, water, paths, bits, dry, bare, same_rule)) return false;
    if (bare ? !std::ranges::equal(mask.paths(), paths) : !mask.paths().empty()) return false;
    if (!dry) return mask.water().empty();
    return same_water(mask.water(), water);
}

bool extend_dense_mask(DenseMask& mask, std::span<const ScatterLayer> layers, std::span<const Water> water,
                       const DenseMaskBits& bits, std::vector<ScatterArea>& added, std::span<const SurfacedPath> paths) {
    // Every rule the same but for dabs added after its own.
    const auto grown = [](const DenseMaskRule& r, const ScatterLayer& l) {
        const bool outlined = l.outline.size() >= 3;
        return r.area == l.area && r.keep_out_of_water == l.keep_out_of_water && r.keep_off_paths == l.keep_off_paths &&
               (outlined ? r.outline == l.outline : r.outline.empty()) && r.erase.size() <= l.erase.size() &&
               std::equal(r.erase.begin(), r.erase.end(), l.erase.begin());
    };
    bool dry = false, bare = false;
    if (!walk_rules(mask, layers, water, paths, bits, dry, bare, grown)) return false;
    if (dry ? !same_water(mask.water(), water) : !mask.water().empty()) return false;
    if (bare ? !std::ranges::equal(mask.paths(), paths) : !mask.paths().empty()) return false;
    usize k = 0;
    const bool wet = has_water(water);
    const bool pathed = !paths.empty();
    for (const ScatterLayer& l : layers) {
        if (!dense_layer_mask_drawn(l, wet, pathed) || bits.bit_of(l.name) < 0) continue;
        DenseMaskRule& r = mask.rules[k++];
        for (usize d = r.erase.size(); d < l.erase.size(); ++d) {
            const ScatterDab& dab = l.erase[d];
            const double radius = dab.radius;
            added.push_back({dab.x - radius, dab.z - radius, dab.x + radius, dab.z + radius});
            r.erase.push_back(dab);
        }
    }
    return true;
}

std::optional<std::vector<DenseMaskChange>> dense_mask_changes(const DenseMask& before, const DenseMask& after) {
    if (before.rules.size() != after.rules.size()) return std::nullopt;
    std::vector<DenseMaskChange> out;
    const auto dab_area = [](const ScatterDab& d) {
        const double r = d.radius;
        return ScatterArea{d.x - r, d.z - r, d.x + r, d.z + r};
    };
    const auto dab_before = [](const ScatterDab& a, const ScatterDab& b) {
        return std::tie(a.x, a.z, a.radius) < std::tie(b.x, b.z, b.radius);
    };
    for (usize k = 0; k < after.rules.size(); ++k) {
        const DenseMaskRule &a = before.rules[k], &b = after.rules[k];
        if (a.bit != b.bit || a.area != b.area || a.outline != b.outline || a.keep_out_of_water != b.keep_out_of_water ||
            a.keep_off_paths != b.keep_off_paths) {
            return std::nullopt;
        }
        if (a.erase == b.erase) continue;
        std::vector<ScatterDab> x = a.erase, y = b.erase, changed;
        std::sort(x.begin(), x.end(), dab_before);
        std::sort(y.begin(), y.end(), dab_before);
        std::set_symmetric_difference(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(changed), dab_before);
        for (const ScatterDab& d : changed) out.push_back({dab_area(d), std::nullopt, 0.0f});
    }
    // Paths: the cells (k_cell_size squares) where what covers them changed, so a path moved in
    // one place makes the masks near there alone again.
    if (!std::ranges::equal(before.paths(), after.paths())) {
        // (Those alike in both, counted from either end and in place between, add the same to both.)
        const auto &a = before.paths(), &b = after.paths();
        usize first = 0, last = 0;
        const usize shared = std::min(a.size(), b.size());
        while (first < shared && a[first] == b[first]) ++first;
        while (last < shared - first && a[a.size() - 1 - last] == b[b.size() - 1 - last]) ++last;
        std::vector<SurfacedPath> old_ones, new_ones;
        const bool paired = a.size() == b.size();
        for (usize k = first; k < a.size() - last; ++k) if (!paired || !(a[k] == b[k])) old_ones.push_back(a[k]);
        for (usize k = first; k < b.size() - last; ++k) if (!paired || !(a[k] == b[k])) new_ones.push_back(b[k]);
        const PathTiles was = path_tiles(old_ones, k_cell_size), now = path_tiles(new_ones, k_cell_size);
        for (const CellCoord c : changed_path_tiles(was, now)) {
            out.push_back({{c.x * k_cell_size, c.z * k_cell_size, (c.x + 1) * k_cell_size, (c.z + 1) * k_cell_size},
                           std::nullopt, 0.0f});
        }
    }
    // Water: each body changed, added or gone, its old and new bounds (one taken from the middle
    // moves the rest: they count as changed); a lake's level alone, once, marked so. The sea:
    // everywhere.
    const std::span<const Water> was = before.water(), now = after.water();
    for (usize k = 0; k < std::max(was.size(), now.size()); ++k) {
        const Water* a = k < was.size() ? &was[k] : nullptr;
        const Water* b = k < now.size() ? &now[k] : nullptr;
        if (a != nullptr && b != nullptr && same_water_shape(*a, *b)) continue;
        if (a != nullptr && b != nullptr && a->kind == WaterKind::lake && b->kind == WaterKind::lake &&
            a->visible == b->visible && a->outline == b->outline && a->path == b->path) {
            out.push_back({water_area(*b), k, a->level});
            continue;
        }
        for (const Water* w : {a, b}) {
            if (w == nullptr) continue;
            if (w->kind == WaterKind::sea) return std::nullopt;
            out.push_back({water_area(*w), std::nullopt, 0.0f});
        }
    }
    return out;
}

bool under_water(std::span<const Water> water, double x, double z, double ground) {
    const std::optional<WaterHere> here = water_at(water, x, z);
    if (here && ground < static_cast<double>(here->level)) return true;
    // (A sea's high tide: what it covers twice a day grows nothing.)
    return std::any_of(water.begin(), water.end(), [ground](const Water& w) {
        return w.visible && w.kind == WaterKind::sea && w.tide > 0.0f && ground < static_cast<double>(high_water(w));
    });
}

bool dense_mask_allows(const DenseMaskRule& rule, std::span<const Water> water, double x, double z,
                       std::optional<double> ground, std::span<const SurfacedPath> paths) {
    if (rule.area && (x < rule.area->from_x || x > rule.area->to_x || z < rule.area->from_z || z > rule.area->to_z)) {
        return false;
    }
    if (rule.outline.size() >= 3 && !inside_outline(rule.outline, x, z)) return false;
    for (const ScatterDab& d : rule.erase) {
        const double dx = x - d.x, dz = z - d.z, r = d.radius;
        if (dx * dx + dz * dz <= r * r) return false;
    }
    if (rule.keep_off_paths) {
        for (const SurfacedPath& p : paths) {
            if (path_cover(p, x, z) > k_path_bare_cover) return false;
        }
    }
    return !(rule.keep_out_of_water && ground && under_water(water, x, z, *ground));
}

double dense_mask_texel(i32 tile, u32 i, double tile_size) {
    return (static_cast<double>(tile) + (static_cast<double>(i) + 0.5) / k_dense_mask_side) * tile_size;
}

namespace {

constexpr u32 k_side = k_dense_mask_side;
constexpr usize k_texels = usize{k_side} * k_side;

Box tile_box(CellCoord tile, double size) {
    return {tile.x * size, tile.z * size, (tile.x + 1) * size, (tile.z + 1) * size};
}

// The tile's height samples with the far row and column from the tiles past it, as height_at
// reads them: (samples + 1)^2, row by row (none: no tile).
std::vector<float> sample_grid(const Terrain& t, CellCoord tile) {
    const Terrain::Heights* own = t.find(tile);
    if (own == nullptr) return {};
    const u32 n = t.samples();
    const usize side = usize{n} + 1;
    std::vector<float> g(side * side);
    const i64 i0 = i64{tile.x} * n, j0 = i64{tile.z} * n;
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            // (A hole in the next tile's first row or column: none, NaN here as in the tile's own.)
            g[usize{j} * side + i] = i < n && j < n ? (*own)[usize{j} * n + i]
                                                    : t.sample(i0 + i, j0 + j, &tile).value_or(std::numeric_limits<float>::quiet_NaN());
        }
    }
    return g;
}

// The ground at each texel's centre, exactly as height_at has it (NaN: a hole), and the lowest and
// highest of those that are not holes.
struct TileGround {
    std::vector<float> texels; // none: no tile
    float lo = std::numeric_limits<float>::infinity();
    float hi = -std::numeric_limits<float>::infinity();
    bool holes = false;
};

TileGround tile_ground(const Terrain& t, CellCoord tile) {
    TileGround out;
    const std::vector<float> g = sample_grid(t, tile);
    if (g.empty()) return out;
    const u32 n = t.samples();
    const usize side = usize{n} + 1;
    const double size = t.tile_size(), s = t.spacing();
    // Along each axis: the square a texel's centre is in, and how far across it.
    std::array<usize, k_side> fi{}, fj{};
    std::array<double, k_side> fa{}, fb{};
    const auto axis = [&](i32 c, u32 k, usize& f, double& frac) {
        const double v = dense_mask_texel(c, k, size);
        const double u = std::clamp((v - static_cast<double>(c) * size) / s, 0.0, static_cast<double>(n));
        const double fu = std::min(std::floor(u), static_cast<double>(n - 1));
        f = static_cast<usize>(fu);
        frac = u - fu;
    };
    for (u32 k = 0; k < k_side; ++k) {
        axis(tile.x, k, fi[k], fa[k]);
        axis(tile.z, k, fj[k], fb[k]);
    }
    out.texels.resize(k_texels);
    for (u32 j = 0; j < k_side; ++j) {
        const float* row = g.data() + fj[j] * side;
        const double b = fb[j];
        for (u32 i = 0; i < k_side; ++i) {
            const usize c = fi[i];
            const double a = fa[i];
            const double h00 = row[c], h10 = row[c + 1], h01 = row[c + side], h11 = row[c + side + 1];
            // (The square's two triangles meet on its (0, 0)-(1, 1) diagonal.)
            const double h = b >= a ? h00 + a * (h11 - h01) + b * (h01 - h00) : h00 + a * (h10 - h00) + b * (h11 - h10);
            const auto v = static_cast<float>(h);
            out.texels[usize{j} * k_side + i] = v;
            if (std::isnan(v)) {
                out.holes = true;
                continue;
            }
            out.lo = std::min(out.lo, v);
            out.hi = std::max(out.hi, v);
        }
    }
    return out;
}

// Whether segment a-b meets the box (edges included).
bool segment_meets_box(double ax, double az, double bx, double bz, const Box& box) {
    double t0 = 0.0, t1 = 1.0;
    const double dx = bx - ax, dz = bz - az;
    const double p[4] = {-dx, dx, -dz, dz};
    const double q[4] = {ax - box.x0, box.x1 - ax, az - box.z0, box.z1 - az};
    for (int k = 0; k < 4; ++k) {
        if (p[k] == 0.0) {
            if (q[k] < 0.0) return false;
            continue;
        }
        const double r = q[k] / p[k];
        if (p[k] < 0.0) {
            if (r > t1) return false;
            t0 = std::max(t0, r);
        } else {
            if (r < t0) return false;
            t1 = std::min(t1, r);
        }
    }
    return true;
}

// Where a box is against a lake's shore: 1 wholly inside, -1 wholly outside, 0 the shore crosses it
// (a millimetre round it counts). `edges`: the shore's edges (from point q = p - 1 to p, as p)
// whose z reaches the box's, the only ones a row of it can cross.
int against_shore(std::span<const WaterPoint> shore, const Box& box, std::vector<usize>& edges) {
    edges.clear();
    const Box near = box.grown(1e-3);
    for (usize p = 0, q = shore.size() - 1; p < shore.size(); q = p++) {
        const WaterPoint &a = shore[p], &c = shore[q];
        if (std::max(a.z, c.z) < near.z0 || std::min(a.z, c.z) > near.z1) continue;
        edges.push_back(p);
    }
    bool crossed = false, in = false;
    const double x = 0.5 * (box.x0 + box.x1), z = 0.5 * (box.z0 + box.z1);
    for (const usize p : edges) {
        const WaterPoint &a = shore[p], &c = shore[p == 0 ? shore.size() - 1 : p - 1];
        crossed = crossed || segment_meets_box(a.x, a.z, c.x, c.z, near);
        if ((a.z > z) != (c.z > z) && x < a.x + (z - a.z) / (c.z - a.z) * (c.x - a.x)) in = !in;
    }
    return crossed ? 0 : (in ? 1 : -1);
}

// The texels of the tile under water (1; none: no texel), body by body over the texels it may
// cover: a body whose surface is nowhere over the tile's ground skips it; the sea, and a lake whose
// shore holds the whole tile, compare heights alone; a lake crossing the tile by the shore's edges
// reaching it crossing each row (as water.cpp's inside); a river by its stretches near the tile
// (the nearest that reaches a texel, as water_at).
std::vector<u8> wet_texels(std::span<const Water> water, const Terrain& terrain, CellCoord tile) {
    std::vector<u8> wet;
    const double size = terrain.tile_size();
    const Box box = tile_box(tile, size);
    TileGround ground; // (looked up once, when some body reaches the tile)
    bool looked = false;
    // Whether a body whose surface is at most `top` may be over some texel's ground.
    const auto over_ground = [&](float top) {
        if (!looked) {
            ground = tile_ground(terrain, tile);
            looked = true;
        }
        return !ground.texels.empty() && top > ground.lo;
    };
    const auto wet_ready = [&] {
        if (wet.empty()) wet.assign(k_texels, 0);
    };
    // Every texel whose ground is under `level`.
    const auto under = [&](float level) {
        wet_ready();
        if (!ground.holes && ground.hi < level) {
            std::fill(wet.begin(), wet.end(), u8{1});
            return;
        }
        for (usize k = 0; k < k_texels; ++k) {
            if (ground.texels[k] < level) wet[k] = 1;
        }
    };
    const auto mark = [&](u32 i, u32 j, float level) {
        const usize k = usize{j} * k_side + i;
        if (ground.texels[k] < level) {
            wet_ready();
            wet[k] = 1;
        }
    };
    std::vector<double> crosses;
    std::vector<usize> edges;
    for (const Water& w : water) {
        if (!w.visible) continue;
        if (w.kind == WaterKind::sea) {
            if (over_ground(high_water(w))) under(high_water(w));
            continue;
        }
        const ScatterArea b = water_area(w);
        if (b.to_x < box.x0 || b.from_x > box.x1 || b.to_z < box.z0 || b.from_z > box.z1) continue;
        if (w.kind == WaterKind::lake) {
            if (w.outline.size() < 3 || !over_ground(w.level)) continue;
            const std::span<const WaterPoint> shore = w.outline;
            const int against = against_shore(shore, box, edges);
            if (against < 0) continue;
            if (against > 0) {
                under(w.level);
                continue;
            }
            for (u32 j = 0; j < k_side; ++j) {
                const double z = dense_mask_texel(tile.z, j, size);
                crosses.clear();
                for (const usize p : edges) {
                    const WaterPoint &a = shore[p], &c = shore[p == 0 ? shore.size() - 1 : p - 1];
                    if ((a.z > z) != (c.z > z)) crosses.push_back(a.x + (z - a.z) / (c.z - a.z) * (c.x - a.x));
                }
                if (crosses.empty()) continue;
                for (u32 i = 0; i < k_side; ++i) {
                    const double x = dense_mask_texel(tile.x, i, size);
                    usize n = 0;
                    for (const double cx : crosses) n += x < cx ? 1 : 0;
                    if (n % 2 == 1) mark(i, j, w.level);
                }
            }
            continue;
        }
        // A river: its stretches near the tile.
        std::vector<usize> near;
        float top = -std::numeric_limits<float>::infinity();
        for (usize s = 0; s + 1 < w.path.size(); ++s) {
            const RiverPoint &a = w.path[s], &c = w.path[s + 1];
            const double h = 0.5 * std::max(a.width, c.width);
            if (std::max(a.x, c.x) + h < box.x0 || std::min(a.x, c.x) - h > box.x1 || std::max(a.z, c.z) + h < box.z0 ||
                std::min(a.z, c.z) - h > box.z1) {
                continue;
            }
            near.push_back(s);
            top = std::max({top, a.level, c.level});
        }
        if (near.empty() || !over_ground(top)) continue;
        for (u32 j = 0; j < k_side; ++j) {
            const double z = dense_mask_texel(tile.z, j, size);
            for (u32 i = 0; i < k_side; ++i) {
                const double x = dense_mask_texel(tile.x, i, size);
                double nearest = std::numeric_limits<double>::infinity(), nearness = 0.0;
                std::optional<WaterHere> best;
                for (const usize s : near) {
                    const std::optional<WaterHere> h = water_part_at(w, s, x, z, nearness);
                    if (h && nearness < nearest) {
                        nearest = nearness;
                        best = h;
                    }
                }
                if (best) mark(i, j, best->level);
            }
        }
    }
    return wet;
}

} // namespace

bool dense_mask_keeps_tile(const DenseMask& after, const DenseMaskChange& change, const Terrain& terrain, CellCoord tile) {
    const std::span<const Water> water = after.water();
    if (!change.lake || *change.lake >= water.size()) return false;
    const Water& w = water[*change.lake];
    if (w.kind != WaterKind::lake || w.outline.size() < 3) return false;
    const float low = std::min(w.level, change.level_before), high = std::max(w.level, change.level_before);
    // The ground's lowest and highest (a texel's lies between its square's corners).
    const std::vector<float> g = sample_grid(terrain, tile);
    float lo = std::numeric_limits<float>::infinity(), hi = -lo;
    for (const float v : g) {
        if (std::isnan(v)) continue;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    if (!(lo <= hi) || lo >= high) return true; // (no ground, or over both: dry by it both times)
    std::vector<usize> edges;
    const int against = against_shore(w.outline, tile_box(tile, terrain.tile_size()), edges);
    return against < 0 || (against > 0 && hi < low); // (outside it, or under both: wet both times)
}

std::vector<u16> dense_mask_tile(const DenseMask& mask, const Terrain& terrain, CellCoord tile) {
    std::vector<u16> out(k_texels, 0);
    if (mask.rules.empty()) return out;
    const double size = terrain.tile_size();
    const Box box = tile_box(tile, size);
    std::vector<u8> wet;
    if (keeps_dry(mask.rules)) wet = wet_texels(mask.water(), terrain, tile);
    // Texels on a trail or road (cover over a half; none: no path reaches the tile).
    std::vector<u8> bare;
    if (keeps_bare(mask.rules) && !mask.paths().empty()) {
        std::vector<float> cover(k_texels, 0.0f);
        const double texel = size / k_side;
        path_cover_grid(mask.paths(), dense_mask_texel(tile.x, 0, size), dense_mask_texel(tile.z, 0, size), texel, k_side,
                        cover);
        for (usize k = 0; k < k_texels; ++k) {
            if (cover[k] > k_path_bare_cover) {
                if (bare.empty()) bare.assign(k_texels, 0);
                bare[k] = 1;
            }
        }
    }
    std::vector<double> xs(k_side), zs(k_side);
    for (u32 i = 0; i < k_side; ++i) {
        xs[i] = dense_mask_texel(tile.x, i, size);
        zs[i] = dense_mask_texel(tile.z, i, size);
    }
    for (const DenseMaskRule& r : mask.rules) {
        const u16 bit = static_cast<u16>(1u << r.bit);
        if (r.area && (r.area->to_x < box.x0 || r.area->from_x > box.x1 || r.area->to_z < box.z0 || r.area->from_z > box.z1)) {
            continue; // (none of the tile inside)
        }
        const bool outlined = r.outline.size() >= 3;
        Box ob{0.0, 0.0, -1.0, -1.0};
        if (outlined) {
            ob = {r.outline[0].x, r.outline[0].z, r.outline[0].x, r.outline[0].z};
            for (const GroundPoint& p : r.outline) {
                ob = {std::min(ob.x0, p.x), std::min(ob.z0, p.z), std::max(ob.x1, p.x), std::max(ob.z1, p.z)};
            }
            if (ob.x1 < box.x0 || ob.x0 > box.x1 || ob.z1 < box.z0 || ob.z0 > box.z1) continue;
        }
        const DabsNear erased(r.erase, box);
        const bool dry = r.keep_out_of_water && !wet.empty();
        const bool off = r.keep_off_paths && !bare.empty();
        for (u32 j = 0; j < k_side; ++j) {
            const double z = zs[j];
            if (r.area && (z < r.area->from_z || z > r.area->to_z)) continue;
            if (outlined && (z < ob.z0 || z > ob.z1)) continue;
            u16* row = out.data() + usize{j} * k_side;
            for (u32 i = 0; i < k_side; ++i) {
                const double x = xs[i];
                if (r.area && (x < r.area->from_x || x > r.area->to_x)) continue;
                if (dry && wet[usize{j} * k_side + i] != 0) continue;
                if (off && bare[usize{j} * k_side + i] != 0) continue;
                if (outlined && (x < ob.x0 || x > ob.x1 || !inside_outline(r.outline, x, z))) continue;
                if (!erased.empty() && erased.holds(x, z)) continue;
                row[i] = static_cast<u16>(row[i] | bit);
            }
        }
    }
    return out;
}

} // namespace giant::world
