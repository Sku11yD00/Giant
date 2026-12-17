#include "giant/world/roads.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::world {

namespace {

bool surfaced(const RecipeStep& s) {
    return s.enabled && s.kind == RecipeStepKind::path && s.surface != PathSurface::plain && s.path.size() >= 2;
}

// How far a trail's side wanders, as a share of its edge.
constexpr double k_wander = 1.0 / 3.0;

// The widest half width and the edge past it a path's cover reaches.
double reach_of(const SurfacedPath& p) {
    double widest = 0.0;
    for (const RecipePathSample& s : p.spline) widest = std::max(widest, 0.5 * static_cast<double>(s.width));
    return widest + static_cast<double>(p.edge) * (1.0 + k_wander);
}

double smooth01(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Cover at distance `d` from the spline where its half width is `half`.
float cover_at(const SurfacedPath& p, double x, double z, double d, double half) {
    const double edge = static_cast<double>(p.edge);
    if (d <= half - (p.surface == PathSurface::trail ? edge * k_wander : 0.0)) return 1.0f;
    double side = half;
    if (p.surface == PathSurface::trail && edge > 0.0) {
        // A worn side, wandering over a few metres (the same everywhere for the same place).
        side += edge * k_wander * static_cast<double>(recipe_noise(x * 0.35, z * 0.35, 7919u));
    }
    if (edge <= 0.0) return d <= side ? 1.0f : 0.0f;
    return static_cast<float>(1.0 - smooth01((d - side) / edge));
}

} // namespace

std::vector<SurfacedPath> surfaced_paths(const GroundRecipe& recipe) {
    std::vector<SurfacedPath> out;
    for (const RecipeStep& s : recipe.steps) {
        if (!surfaced(s)) continue;
        SurfacedPath p;
        p.surface = s.surface;
        p.layer = s.layer;
        p.edge = s.edge;
        p.points = s.path;
        p.spline = recipe_path_spline(s.path);
        if (p.spline.size() < 2) continue;
        const double reach = reach_of(p);
        p.x0 = p.z0 = std::numeric_limits<double>::max();
        p.x1 = p.z1 = std::numeric_limits<double>::lowest();
        for (const RecipePathSample& q : p.spline) {
            p.x0 = std::min(p.x0, q.x - reach);
            p.z0 = std::min(p.z0, q.z - reach);
            p.x1 = std::max(p.x1, q.x + reach);
            p.z1 = std::max(p.z1, q.z + reach);
        }
        out.push_back(std::move(p));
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
        if (p.surface != s.surface || p.layer != s.layer || p.edge != s.edge || p.points != s.path) return false;
    }
    // (A step whose spline came out empty is left out of both alike: surfaced_paths drops it.)
    return k == paths.size();
}

float path_cover(const SurfacedPath& p, double x, double z) {
    float best = 0.0f;
    for (usize i = 0; i + 1 < p.spline.size(); ++i) {
        const RecipePathSample &a = p.spline[i], &b = p.spline[i + 1];
        const double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez;
        const double t = len2 > 0.0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / len2, 0.0, 1.0) : 0.0;
        const double dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
        const double half = 0.5 * (static_cast<double>(a.width) + (static_cast<double>(b.width) - static_cast<double>(a.width)) * t);
        best = std::max(best, cover_at(p, x, z, std::sqrt(dx * dx + dz * dz), half));
    }
    return best;
}

namespace {

// One segment's cover on the grid (as path_cover_grid).
void cover_segment(const SurfacedPath& p, usize s, double x0, double z0, double spacing, u32 n, std::span<float> out) {
    const double gx1 = x0 + spacing * (n - 1), gz1 = z0 + spacing * (n - 1);
    const double extra = static_cast<double>(p.edge) * (1.0 + k_wander);
    const RecipePathSample &a = p.spline[s], &b = p.spline[s + 1];
    const double ha = 0.5 * static_cast<double>(a.width), hb = 0.5 * static_cast<double>(b.width);
    const double r = std::max(ha, hb) + extra;
    const double bx0 = std::min(a.x, b.x) - r, bx1 = std::max(a.x, b.x) + r;
    const double bz0 = std::min(a.z, b.z) - r, bz1 = std::max(a.z, b.z) + r;
    if (bx1 < x0 || bx0 > gx1 || bz1 < z0 || bz0 > gz1) return;
    const auto first = [&](double v, double o) {
        return static_cast<u32>(std::clamp(std::ceil((v - o) / spacing), 0.0, static_cast<double>(n)));
    };
    const auto last = [&](double v, double o) {
        return static_cast<u32>(std::clamp(std::floor((v - o) / spacing) + 1.0, 0.0, static_cast<double>(n)));
    };
    const u32 i0 = first(bx0, x0), i1 = last(bx1, x0), j0 = first(bz0, z0), j1 = last(bz1, z0);
    const double ex = b.x - a.x, ez = b.z - a.z, len2 = ex * ex + ez * ez;
    for (u32 j = j0; j < j1; ++j) {
        const double z = z0 + spacing * j;
        float* row = out.data() + usize{j} * n;
        for (u32 i = i0; i < i1; ++i) {
            if (row[i] >= 1.0f) continue;
            const double x = x0 + spacing * i;
            const double t = len2 > 0.0 ? std::clamp(((x - a.x) * ex + (z - a.z) * ez) / len2, 0.0, 1.0) : 0.0;
            const double dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
            const double d2 = dx * dx + dz * dz;
            if (d2 > r * r) continue;
            row[i] = std::max(row[i], cover_at(p, x, z, std::sqrt(d2), ha + (hb - ha) * t));
        }
    }
}

bool grid_ok(double spacing, u32 n, std::span<float> out) { return n > 0 && spacing > 0.0 && out.size() >= usize{n} * n; }

} // namespace

void path_cover_grid(std::span<const SurfacedPath> paths, double x0, double z0, double spacing, u32 n,
                     std::span<float> out, bool painted_only) {
    if (!grid_ok(spacing, n, out)) return;
    const double gx1 = x0 + spacing * (n - 1), gz1 = z0 + spacing * (n - 1);
    for (const SurfacedPath& p : paths) {
        if (painted_only && p.layer == 0) continue;
        if (p.x1 < x0 || p.x0 > gx1 || p.z1 < z0 || p.z0 > gz1) continue;
        for (usize s = 0; s + 1 < p.spline.size(); ++s) cover_segment(p, s, x0, z0, spacing, n, out);
    }
}

void path_cover_segments(std::span<const SurfacedPath> paths, std::span<const PathSegment> segments, double x0, double z0,
                         double spacing, u32 n, std::span<float> out) {
    if (!grid_ok(spacing, n, out)) return;
    for (const PathSegment& g : segments) {
        if (g.path >= paths.size() || g.segment + 1 >= paths[g.path].spline.size()) continue;
        cover_segment(paths[g.path], g.segment, x0, z0, spacing, n, out);
    }
}

std::vector<std::pair<CellCoord, PathSegment>> path_segment_tiles(std::span<const SurfacedPath> paths, double tile_size) {
    std::vector<std::pair<CellCoord, PathSegment>> out;
    if (!(tile_size > 0.0)) return out;
    for (usize k = 0; k < paths.size(); ++k) {
        const SurfacedPath& p = paths[k];
        const double extra = static_cast<double>(p.edge) * (1.0 + k_wander);
        for (usize s = 0; s + 1 < p.spline.size(); ++s) {
            const RecipePathSample &a = p.spline[s], &b = p.spline[s + 1];
            const double r = 0.5 * static_cast<double>(std::max(a.width, b.width)) + extra;
            const auto tile = [&](double v) { return static_cast<i32>(std::floor(v / tile_size)); };
            const i32 tx0 = tile(std::min(a.x, b.x) - r), tx1 = tile(std::max(a.x, b.x) + r);
            const i32 tz0 = tile(std::min(a.z, b.z) - r), tz1 = tile(std::max(a.z, b.z) + r);
            for (i32 z = tz0; z <= tz1; ++z) {
                for (i32 x = tx0; x <= tx1; ++x) {
                    out.push_back({CellCoord{x, z}, PathSegment{static_cast<u32>(k), static_cast<u32>(s)}});
                }
            }
        }
    }
    return out;
}

} // namespace giant::world
