#include "giant/world/roads.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace giant::world {

namespace {

bool surfaced(const RecipeStep& s) {
    return s.enabled && s.kind == RecipeStepKind::path && s.surface != PathSurface::plain && s.path.size() >= 2;
}

// How far a trail's side wanders, as a share of its edge.
constexpr double k_wander = 1.0 / 3.0;
// The wander's bumps: this many to a metre, for edges up to k_wander_edge metres; wider edges get
// bumps as much wider, so the side's slope across the ground stays the same.
constexpr double k_wander_pitch = 0.35;
constexpr double k_wander_edge = 3.0;
// A piece of a line is at most this share of its reach long (see SurfacedPath::line).
constexpr double k_piece_of_reach = 1.0 / 6.0;
constexpr usize k_most_stride = 16;

double smooth01(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The cover where a point is `excess` past the half width (its distance from the line less the
// half width there; negative inside).
float cover_of(const SurfacedPath& p, double x, double z, double excess) {
    const double edge = static_cast<double>(p.edge);
    const bool trail = p.surface == PathSurface::trail && edge > 0.0;
    if (excess <= (trail ? -edge * k_wander : 0.0)) return 1.0f;
    if (excess > edge * (trail ? 1.0 + k_wander : 1.0)) return 0.0f;
    if (trail) {
        // A worn side, wandering over a few metres (the same everywhere for the same place).
        // The wander's bumps grow with a wide edge: bumps a few metres across pushed a wide edge so
        // far that patches came loose from the side (grass islands in the trail, bare ones outside).
        const double pitch = k_wander_pitch * std::min(1.0, k_wander_edge / edge);
        excess -= edge * k_wander * static_cast<double>(recipe_noise(x * pitch, z * pitch, 7919u));
    }
    if (edge <= 0.0) return excess <= 0.0 ? 1.0f : 0.0f;
    return static_cast<float>(1.0 - smooth01(excess / edge));
}

// Distance from (x, z) to the piece a-b less the half width there.
double excess_at(const RecipePathSample& a, const RecipePathSample& b, double x, double z) {
    const double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez;
    const double t = len2 > 0.0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / len2, 0.0, 1.0) : 0.0;
    const double dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
    const double half = 0.5 * (static_cast<double>(a.width) + (static_cast<double>(b.width) - static_cast<double>(a.width)) * t);
    return std::sqrt(dx * dx + dz * dz) - half;
}

bool grid_ok(double spacing, u32 n, std::span<float> out) { return n > 0 && spacing > 0.0 && out.size() >= usize{n} * n; }

// The least excess of a piece over the grid's points within its reach (a capsule round it), into
// `least` (n * n): row by row, only the row's span inside the capsule.
void piece_excess(const SurfacedPath& p, usize s, double x0, double z0, double spacing, u32 n, std::span<float> least) {
    const RecipePathSample &a = p.line[s], &b = p.line[s + 1];
    const double extra = static_cast<double>(p.edge) * (1.0 + k_wander);
    const double r = 0.5 * static_cast<double>(std::max(a.width, b.width)) + extra;
    const double last = spacing * (n - 1);
    const double bz0 = std::min(a.z, b.z) - r - z0, bz1 = std::max(a.z, b.z) + r - z0;
    if (bz1 < 0.0 || bz0 > last || std::max(a.x, b.x) + r < x0 || std::min(a.x, b.x) - r > x0 + last) return;
    const auto index = [&](double v, bool up) {
        const double k = up ? std::ceil(v / spacing) : std::floor(v / spacing);
        return static_cast<i64>(std::clamp(k, -1.0, static_cast<double>(n)));
    };
    const i64 count = static_cast<i64>(n);
    const i64 j0 = std::max<i64>(index(bz0, true), 0), j1 = std::min<i64>(index(bz1, false), count - 1);
    const double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez, len = std::sqrt(len2);
    for (i64 j = j0; j <= j1; ++j) {
        const double z = z0 + spacing * static_cast<double>(j);
        // The row's span inside the capsule: the hull of the end discs' spans and the band's.
        double lo = std::numeric_limits<double>::max(), hi = std::numeric_limits<double>::lowest();
        for (const RecipePathSample* e : {&a, &b}) {
            const double dz = z - e->z, w2 = r * r - dz * dz;
            if (w2 < 0.0) continue;
            const double w = std::sqrt(w2);
            lo = std::min(lo, e->x - w);
            hi = std::max(hi, e->x + w);
        }
        if (len > 0.0) {
            // Along: 0 <= (x - a.x) ex + (z - a.z) ez <= len2; across: |(x - a.x) ez - (z - a.z) ex| <= r len.
            double blo = std::numeric_limits<double>::lowest(), bhi = std::numeric_limits<double>::max();
            const auto within = [&](double coef, double c0, double low, double high) {
                // low <= coef * (x - a.x) + c0 <= high
                if (coef == 0.0) {
                    if (c0 < low || c0 > high) blo = 1.0, bhi = 0.0;
                    return;
                }
                double u = (low - c0) / coef + a.x, v = (high - c0) / coef + a.x;
                if (u > v) std::swap(u, v);
                blo = std::max(blo, u);
                bhi = std::min(bhi, v);
            };
            within(ex, (z - a.z) * ez, 0.0, len2);
            within(ez, -(z - a.z) * ex, -r * len, r * len);
            if (blo <= bhi) {
                lo = std::min(lo, blo);
                hi = std::max(hi, bhi);
            }
        }
        if (lo > hi) continue;
        // (A hair wider than the capsule: a point on its rim is in, whatever the rounding.)
        const double slack = 1e-6 * (1.0 + r);
        const i64 i0 = std::max<i64>(index(lo - slack - x0, true), 0);
        const i64 i1 = std::min<i64>(index(hi + slack - x0, false), count - 1);
        float* row = least.data() + static_cast<usize>(j) * n;
        for (i64 i = i0; i <= i1; ++i) {
            const double x = x0 + spacing * static_cast<double>(i);
            float& v = row[static_cast<usize>(i)];
            v = std::min(v, static_cast<float>(excess_at(a, b, x, z)));
        }
    }
}

// One path's runs onto the grid: their least excess, then cover raised into `out` (`least`:
// scratch, n * n).
void cover_pieces(const SurfacedPath& p, std::span<const PathRun> runs, double x0, double z0, double spacing, u32 n,
                  std::span<float> out, std::vector<float>& least) {
    least.assign(usize{n} * n, std::numeric_limits<float>::infinity());
    for (const PathRun& run : runs) {
        for (usize s = run.first; s <= run.last && s + 1 < p.line.size(); ++s) piece_excess(p, s, x0, z0, spacing, n, least);
    }
    for (u32 j = 0; j < n; ++j) {
        const double z = z0 + spacing * j;
        for (u32 i = 0; i < n; ++i) {
            const usize k = usize{j} * n + i;
            if (!std::isfinite(least[k]) || out[k] >= 1.0f) continue;
            out[k] = std::max(out[k], cover_of(p, x0 + spacing * i, z, static_cast<double>(least[k])));
        }
    }
}

u64 mix(u64 h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

template <typename T>
u64 bits_of(T v) {
    static_assert(sizeof(T) <= sizeof(u64));
    u64 out = 0;
    std::memcpy(&out, &v, sizeof v);
    return out;
}

} // namespace

namespace {

// The path of a step as the paint and the masks read it (no line: nothing lies on it).
SurfacedPath surfaced_path(const RecipeStep& s) {
    SurfacedPath p;
    p.surface = s.surface;
    p.layer = s.layer;
    p.edge = s.edge;
    p.points = s.path;
    const std::vector<RecipePathSample> spline = recipe_path_spline(s.path);
    if (spline.size() < 2) return p;
    double widest = 0.0;
    for (const RecipePathSample& q : spline) widest = std::max(widest, 0.5 * static_cast<double>(q.width));
    p.reach = widest + static_cast<double>(s.edge) * (1.0 + k_wander);
    const usize stride = std::clamp<usize>(static_cast<usize>(p.reach * k_piece_of_reach), 1, k_most_stride);
    for (usize k = 0; k < spline.size(); k += stride) p.line.push_back(spline[k]);
    if ((spline.size() - 1) % stride != 0) p.line.push_back(spline.back());
    p.x0 = p.z0 = std::numeric_limits<double>::max();
    p.x1 = p.z1 = std::numeric_limits<double>::lowest();
    for (const RecipePathSample& q : p.line) {
        p.x0 = std::min(p.x0, q.x - p.reach);
        p.z0 = std::min(p.z0, q.z - p.reach);
        p.x1 = std::max(p.x1, q.x + p.reach);
        p.z1 = std::max(p.z1, q.z + p.reach);
    }
    return p;
}

bool is_of(const SurfacedPath& p, const RecipeStep& s) {
    return p.surface == s.surface && p.layer == s.layer && p.edge == s.edge && p.points == s.path;
}

} // namespace

std::vector<SurfacedPath> surfaced_paths(const GroundRecipe& recipe) {
    std::vector<SurfacedPath> out;
    for (const RecipeStep& s : recipe.steps) {
        if (!surfaced(s)) continue;
        SurfacedPath p = surfaced_path(s);
        if (!p.line.empty()) out.push_back(std::move(p));
    }
    return out;
}

PathsChange follow_surfaced_paths(std::vector<SurfacedPath>& paths, const GroundRecipe& recipe, bool painted_only) {
    PathsChange out;
    std::vector<const RecipeStep*> steps;
    for (const RecipeStep& s : recipe.steps) {
        if (surfaced(s) && (!painted_only || s.layer != 0)) steps.push_back(&s);
    }
    std::vector<SurfacedPath> old = std::move(paths);
    std::vector<u8> taken(old.size(), 0);
    paths.clear();
    paths.reserve(steps.size());
    std::vector<u32> fresh;
    for (usize k = 0; k < steps.size(); ++k) {
        // (Counted from either end: where one came or went the rest are still found.)
        const usize from_end = steps.size() - k;
        usize at = old.size();
        if (k < old.size() && taken[k] == 0 && is_of(old[k], *steps[k])) {
            at = k;
        } else if (from_end <= old.size() && taken[old.size() - from_end] == 0 && is_of(old[old.size() - from_end], *steps[k])) {
            at = old.size() - from_end;
        }
        if (at < old.size()) {
            taken[at] = 1;
            out.renumbered = out.renumbered || at != paths.size();
            paths.push_back(std::move(old[at]));
            continue;
        }
        SurfacedPath p = surfaced_path(*steps[k]);
        if (p.line.empty()) continue;
        fresh.push_back(static_cast<u32>(paths.size()));
        paths.push_back(std::move(p));
    }
    out.renumbered = out.renumbered || paths.size() != old.size();
    out.any = out.renumbered || !fresh.empty();
    if (!out.renumbered) {
        for (const u32 k : fresh) out.was.push_back(std::move(old[k]));
        out.changed = std::move(fresh);
    }
    return out;
}

bool has_surfaced_paths(const GroundRecipe& recipe) {
    return std::any_of(recipe.steps.begin(), recipe.steps.end(), surfaced);
}

bool same_surfaced_paths(std::span<const SurfacedPath> paths, const GroundRecipe& recipe) {
    usize k = 0;
    for (const RecipeStep& s : recipe.steps) {
        if (!surfaced(s)) continue;
        if (k >= paths.size()) return false;
        const SurfacedPath& p = paths[k++];
        if (!is_of(p, s)) return false;
    }
    // (A step whose spline came out empty is left out of both alike: surfaced_paths drops it.)
    return k == paths.size();
}

float path_cover(const SurfacedPath& p, double x, double z) {
    double least = std::numeric_limits<double>::infinity();
    for (usize i = 0; i + 1 < p.line.size(); ++i) least = std::min(least, excess_at(p.line[i], p.line[i + 1], x, z));
    // (Rounded to a float, as the grids keep it.)
    return std::isfinite(least) ? cover_of(p, x, z, static_cast<double>(static_cast<float>(least))) : 0.0f;
}

void path_cover_grid(std::span<const SurfacedPath> paths, double x0, double z0, double spacing, u32 n,
                     std::span<float> out, bool painted_only) {
    if (!grid_ok(spacing, n, out)) return;
    const double gx1 = x0 + spacing * (n - 1), gz1 = z0 + spacing * (n - 1);
    std::vector<float> least;
    for (const SurfacedPath& p : paths) {
        if (painted_only && p.layer == 0) continue;
        if (p.line.size() < 2 || p.x1 < x0 || p.x0 > gx1 || p.z1 < z0 || p.z0 > gz1) continue;
        const PathRun all{0, 0, static_cast<u32>(p.line.size() - 2)};
        cover_pieces(p, {&all, 1}, x0, z0, spacing, n, out, least);
    }
}

void path_cover_runs(std::span<const SurfacedPath> paths, std::span<const PathRun> runs, double x0, double z0,
                     double spacing, u32 n, std::span<float> out) {
    if (!grid_ok(spacing, n, out)) return;
    std::vector<float> least;
    // Path by path (each its own edge and wander), runs of one path coming together.
    for (usize k = 0; k < runs.size();) {
        const u32 path = runs[k].path;
        const usize from = k;
        while (k < runs.size() && runs[k].path == path) ++k;
        if (path >= paths.size()) continue;
        cover_pieces(paths[path], runs.subspan(from, k - from), x0, z0, spacing, n, out, least);
    }
}

namespace {

// Calls `each(tile, piece, key)` for every tile each piece of a path's line reaches, piece by piece.
template <typename Each> void each_piece_tile(const SurfacedPath& p, double tile_size, const Each& each) {
    const auto tile = [&](double v) {
        return static_cast<i32>(std::clamp(std::floor(v / tile_size), -2147483648.0, 2147483647.0));
    };
    const u64 of_path = mix(bits_of(p.edge) ^ (u64{p.layer} << 40) ^ (u64{static_cast<u8>(p.surface)} << 48));
    const double extra = static_cast<double>(p.edge) * (1.0 + k_wander);
    for (usize s = 0; s + 1 < p.line.size(); ++s) {
        const RecipePathSample &a = p.line[s], &b = p.line[s + 1];
        const double r = 0.5 * static_cast<double>(std::max(a.width, b.width)) + extra;
        const i32 tx0 = tile(std::min(a.x, b.x) - r), tx1 = tile(std::max(a.x, b.x) + r);
        const i32 tz0 = tile(std::min(a.z, b.z) - r), tz1 = tile(std::max(a.z, b.z) + r);
        // The piece wherever it is in the line: its ends and widths (summed into the key, so
        // where it is in the line is not part of it).
        const u64 widths = bits_of(a.width) << 32 | bits_of(b.width);
        const u64 piece = mix(of_path ^ mix(bits_of(a.x) ^ mix(bits_of(a.z) ^ mix(bits_of(b.x) ^ mix(bits_of(b.z) ^ widths)))));
        for (i32 z = tz0; z <= tz1; ++z) {
            for (i32 x = tx0; x <= tx1; ++x) each(CellCoord{x, z}, static_cast<u32>(s), piece);
        }
    }
}

// Path `k`'s runs into the tiles, among the others' in the paths' order.
void add_path_tiles(PathTiles& tiles, const SurfacedPath& p, u32 k, double tile_size) {
    each_piece_tile(p, tile_size, [&](CellCoord c, u32 s, u64 piece) {
        PathTile& t = tiles[c];
        t.key += piece;
        auto after = t.runs.end();
        while (after != t.runs.begin() && (after - 1)->path > k) --after;
        if (after != t.runs.begin() && (after - 1)->path == k && (after - 1)->last + 1 == s) {
            (after - 1)->last = s;
        } else {
            t.runs.insert(after, {k, s, s});
        }
    });
}

} // namespace

PathTiles path_tiles(std::span<const SurfacedPath> paths, double tile_size) {
    PathTiles out;
    if (!(tile_size > 0.0)) return out;
    for (usize k = 0; k < paths.size(); ++k) add_path_tiles(out, paths[k], static_cast<u32>(k), tile_size);
    return out;
}

std::vector<CellCoord> follow_path_tiles(PathTiles& tiles, std::span<const SurfacedPath> paths, const PathsChange& change, double tile_size) {
    if (change.renumbered || !(tile_size > 0.0)) {
        PathTiles now = path_tiles(paths, tile_size);
        std::vector<CellCoord> out = changed_path_tiles(tiles, now);
        tiles = std::move(now);
        return out;
    }
    std::unordered_map<CellCoord, u64, CellCoordHash> keys; // the tiles touched, as they were (0: not there)
    const auto note = [&](CellCoord c) {
        const auto it = tiles.find(c);
        keys.try_emplace(c, it == tiles.end() ? 0 : it->second.key);
    };
    for (usize i = 0; i < change.changed.size(); ++i) {
        const u32 k = change.changed[i];
        each_piece_tile(change.was[i], tile_size, [&](CellCoord c, u32, u64 piece) {
            note(c);
            PathTile& t = tiles[c];
            t.key -= piece;
            std::erase_if(t.runs, [k](const PathRun& r) { return r.path == k; });
        });
        each_piece_tile(paths[k], tile_size, [&](CellCoord c, u32, u64) { note(c); });
        add_path_tiles(tiles, paths[k], k, tile_size);
    }
    std::vector<CellCoord> out;
    for (const auto& [c, key] : keys) {
        const auto it = tiles.find(c);
        const bool gone = it == tiles.end() || it->second.runs.empty();
        if (gone && it != tiles.end()) tiles.erase(it);
        if (gone || it->second.key != key) out.push_back(c);
    }
    return out;
}

std::vector<CellCoord> changed_path_tiles(const PathTiles& before, const PathTiles& after) {
    std::vector<CellCoord> out;
    for (const auto& [cell, t] : before) {
        const auto it = after.find(cell);
        if (it == after.end() || it->second.key != t.key) out.push_back(cell);
    }
    for (const auto& [cell, t] : after) {
        if (!before.contains(cell)) out.push_back(cell);
    }
    return out;
}

} // namespace giant::world
