#include "giant/world/terrain_brush.h"

#include "giant/core/jobs.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace giant::world {

float brush_weight(const Brush& brush, double distance) {
    if (!(brush.radius > 0.0) || distance >= brush.radius) return 0.0f;
    const double falloff = std::clamp(static_cast<double>(brush.falloff), 0.0, 1.0);
    const double inner = brush.radius * (1.0 - falloff);
    if (distance <= inner) return 1.0f;
    const double t = (brush.radius - distance) / (brush.radius - inner); // 1 at inner, 0 at the rim
    return static_cast<float>(t * t * (3.0 - 2.0 * t));
}

namespace {

bool in_i32(i64 v) { return v >= std::numeric_limits<i32>::min() && v <= std::numeric_limits<i32>::max(); }

i64 floor_div(i64 a, i64 b) {
    const i64 q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

} // namespace

namespace {

// The tiles there are among the cells samples [i0, i1] x [j0, j1] reach, row by row.
std::vector<CellCoord> brush_cells(const Terrain& terrain, i64 i0, i64 i1, i64 j0, i64 j1) {
    const i64 n = terrain.samples();
    std::vector<CellCoord> cells;
    for (i64 cz = floor_div(j0, n); cz <= floor_div(j1, n); ++cz) {
        for (i64 cx = floor_div(i0, n); cx <= floor_div(i1, n); ++cx) {
            if (!in_i32(cx) || !in_i32(cz)) continue;
            const CellCoord cell{static_cast<i32>(cx), static_cast<i32>(cz)};
            if (terrain.find(cell) != nullptr) cells.push_back(cell);
        }
    }
    return cells;
}

// A dab's weights, a row of samples at a time: the samples of a row within
// the radius, and the weight from the distance squared (no root where the
// brush is whole, which is most of a big dab).
struct DabWeights {
    DabWeights(const Brush& brush_in, double x_in, double z_in, double spacing_in)
        : brush(brush_in), x(x_in), z(z_in), spacing(spacing_in) {
        const double falloff = std::clamp(static_cast<double>(brush.falloff), 0.0, 1.0);
        const double inner = brush.radius * (1.0 - falloff);
        inner_squared = inner * inner;
        radius_squared = brush.radius * brush.radius;
    }
    // The samples [first, last] of row j (whole-world numbers) the dab may reach (none: first > last).
    void span(i64 j, i64& first, i64& last) const {
        const double dz = static_cast<double>(j) * spacing - z;
        const double half = radius_squared - dz * dz;
        if (half < 0.0) {
            first = 1;
            last = 0;
            return;
        }
        const double reach = std::sqrt(half);
        // (A sample either side more: weight() decides at the rim.)
        first = static_cast<i64>(std::ceil((x - reach) / spacing)) - 1;
        last = static_cast<i64>(std::floor((x + reach) / spacing)) + 1;
    }
    float weight(i64 i, i64 j) const {
        const double dx = static_cast<double>(i) * spacing - x;
        const double dz = static_cast<double>(j) * spacing - z;
        const double squared = dx * dx + dz * dz;
        if (squared >= radius_squared) return 0.0f;
        if (squared <= inner_squared) return 1.0f;
        return brush_weight(brush, std::sqrt(squared));
    }
    const Brush& brush;
    double x, z, spacing;
    double inner_squared = 0.0;
    double radius_squared = 0.0;
};

// A dab over many tiles is worked out a tile at a time on the workers too:
// every tile from the ground as it was (nothing is written until all are
// worked out), so the result is the same on any number of threads.
constexpr usize k_dab_parallel_cells = 8;

void for_cells(JobSystem* jobs, usize count, const std::function<void(usize, usize)>& work) {
    if (jobs != nullptr && count >= k_dab_parallel_cells) {
        jobs->parallel_for(count, 4, work);
    } else {
        work(0, count);
    }
}

} // namespace

void apply_paint(Terrain& terrain, const Brush& brush, u32 layer, bool erase, double x, double z,
                 std::vector<CellCoord>& changed, JobSystem* jobs) {
    if (terrain.empty() || layer < 1 || layer > k_paintable_layers || !(brush.radius > 0.0) || !std::isfinite(x) ||
        !std::isfinite(z)) {
        return;
    }
    const double s = terrain.spacing();
    const i64 n = terrain.samples();
    const auto lo = [&](double v) { return static_cast<i64>(std::ceil((v - brush.radius) / s)); };
    const auto hi = [&](double v) { return static_cast<i64>(std::floor((v + brush.radius) / s)); };
    const i64 i0 = lo(x), i1 = hi(x), j0 = lo(z), j1 = hi(z);
    if (i1 < i0 || j1 < j0) return;
    const float strength = std::clamp(brush.strength, 0.0f, 1.0f);
    const DabWeights weights(brush, x, z, s);
    const std::vector<CellCoord> cells = brush_cells(terrain, i0, i1, j0, j1);
    std::vector<Terrain::Paint> painted(cells.size()); // (empty: nothing of the tile's changes)
    const Terrain& as_it_was = terrain;
    for_cells(jobs, cells.size(), [&](usize begin, usize end) {
        for (usize c = begin; c < end; ++c) {
            const CellCoord cell = cells[c];
            const i64 cx = cell.x, cz = cell.z;
            const Terrain::Paint* source = as_it_was.paint(cell);
            if (erase && source == nullptr) continue; // nothing painted to take off
            Terrain::Paint& paint = painted[c];
            for (i64 j = std::max(j0, cz * n); j <= std::min(j1, cz * n + n - 1); ++j) {
                i64 first = 0, last = 0;
                weights.span(j, first, last);
                for (i64 i = std::max({i0, cx * n, first}); i <= std::min({i1, cx * n + n - 1, last}); ++i) {
                    const float k = weights.weight(i, j) * strength;
                    if (k <= 0.0f) continue;
                    const usize at = static_cast<usize>((j - cz * n) * n + (i - cx * n)) * k_paint_channels + layer - 1;
                    const u8 w = !paint.empty() ? paint[at] : source != nullptr ? (*source)[at] : u8{0};
                    // Rounded away from where it is, so a light brush still gets there.
                    const float to = erase ? 0.0f : 255.0f;
                    const float moved = (to - static_cast<float>(w)) * std::min(k, 1.0f);
                    const float next = std::clamp(static_cast<float>(w) + (moved < 0.0f ? std::floor(moved) : std::ceil(moved)),
                                                  0.0f, 255.0f);
                    if (static_cast<u8>(next) == w) continue;
                    if (paint.empty()) {
                        if (source != nullptr) {
                            paint = *source;
                        } else {
                            paint.assign(static_cast<usize>(n * n) * k_paint_channels, 0);
                        }
                    }
                    paint[at] = static_cast<u8>(next);
                }
            }
        }
    });
    for (usize c = 0; c < cells.size(); ++c) {
        if (painted[c].empty()) continue;
        *terrain.modify_paint(cells[c]) = std::move(painted[c]);
        changed.push_back(cells[c]);
    }
}

void drop_empty_paint(Terrain& terrain, std::span<const CellCoord> cells) {
    for (const CellCoord c : cells) {
        const Terrain::Paint* p = terrain.paint(c);
        if (p != nullptr && std::all_of(p->begin(), p->end(), [](u8 v) { return v == 0; })) terrain.set_paint(c, {});
    }
}

void apply_brush(Terrain& terrain, const Brush& brush, double x, double z, std::vector<CellCoord>& changed,
                 JobSystem* jobs) {
    if (terrain.empty() || !(brush.radius > 0.0) || !std::isfinite(x) || !std::isfinite(z)) return;
    const double s = terrain.spacing();
    const i64 n = terrain.samples();
    // Whole-world sample numbers the brush reaches.
    const auto lo = [&](double v) { return static_cast<i64>(std::ceil((v - brush.radius) / s)); };
    const auto hi = [&](double v) { return static_cast<i64>(std::floor((v + brush.radius) / s)); };
    const i64 i0 = lo(x), i1 = hi(x), j0 = lo(z), j1 = hi(z);
    if (i1 < i0 || j1 < j0) return;
    const DabWeights weights(brush, x, z, s);
    const std::vector<CellCoord> cells = brush_cells(terrain, i0, i1, j0, j1);
    // Fill: a hole's samples are given the mean of the ground round them as it was: what the dab
    // reaches, or (a dab inside a mouth wider than it) the ground a little past it, out to 64
    // samples past its rim; none there either: brush.height. A filled mouth lies level with the
    // ground round it.
    float fill_to = brush.height;
    // (Only a dab that reaches a hole looks for the ground round it: a fill over ground is no work.)
    const auto reaches_hole = [&] {
        for (const CellCoord cell : cells) {
            const Terrain::Heights& tile = *terrain.find(cell);
            for (i64 j = std::max(j0, i64{cell.z} * n); j <= std::min(j1, i64{cell.z} * n + n - 1); ++j) {
                i64 first = 0, last = 0;
                weights.span(j, first, last);
                for (i64 i = std::max({i0, i64{cell.x} * n, first}); i <= std::min({i1, i64{cell.x} * n + n - 1, last}); ++i) {
                    if (std::isnan(tile[static_cast<usize>((j - i64{cell.z} * n) * n + (i - i64{cell.x} * n))])) return true;
                }
            }
        }
        return false;
    };
    if (brush.op == BrushOp::fill && !reaches_hole()) return;
    if (brush.op == BrushOp::fill) {
        for (const double past : {0.0, 4.0, 16.0, 64.0}) {
            const double reach = brush.radius + past * s;
            const i64 a0 = static_cast<i64>(std::ceil((x - reach) / s)), a1 = static_cast<i64>(std::floor((x + reach) / s));
            const i64 b0 = static_cast<i64>(std::ceil((z - reach) / s)), b1 = static_cast<i64>(std::floor((z + reach) / s));
            double sum = 0.0;
            usize count = 0;
            for (const CellCoord cell : brush_cells(terrain, a0, a1, b0, b1)) {
                const Terrain::Heights& tile = *terrain.find(cell);
                for (i64 j = std::max(b0, i64{cell.z} * n); j <= std::min(b1, i64{cell.z} * n + n - 1); ++j) {
                    for (i64 i = std::max(a0, i64{cell.x} * n); i <= std::min(a1, i64{cell.x} * n + n - 1); ++i) {
                        const float h = tile[static_cast<usize>((j - i64{cell.z} * n) * n + (i - i64{cell.x} * n))];
                        const double dx = static_cast<double>(i) * s - x, dz = static_cast<double>(j) * s - z;
                        if (std::isnan(h) || dx * dx + dz * dz >= reach * reach) continue;
                        sum += h;
                        ++count;
                    }
                }
            }
            if (count > 0) {
                fill_to = static_cast<float>(sum / static_cast<double>(count));
                break;
            }
        }
    }
    std::vector<Terrain::Heights> made(cells.size()); // (empty: nothing of the tile's changes)
    const Terrain& as_it_was = terrain;
    for_cells(jobs, cells.size(), [&](usize begin, usize end) {
        for (usize c = begin; c < end; ++c) {
            const CellCoord cell = cells[c];
            const i64 cx = cell.x, cz = cell.z;
            const Terrain::Heights& source = *as_it_was.find(cell);
            // Smooth reads the heights as they were, the tiles' about this one too (no ground: none).
            const Terrain::Heights* about[3][3] = {};
            if (brush.op == BrushOp::smooth) {
                for (i64 dz = -1; dz <= 1; ++dz) {
                    for (i64 dx = -1; dx <= 1; ++dx) {
                        if (in_i32(cx + dx) && in_i32(cz + dz)) {
                            about[dz + 1][dx + 1] = as_it_was.find({static_cast<i32>(cx + dx), static_cast<i32>(cz + dz)});
                        }
                    }
                }
            }
            // (li, lj): a sample by its place in this tile, one out at most.
            const auto old = [&](i64 li, i64 lj, float& value) {
                const i64 tx = li < 0 ? -1 : li >= n ? 1 : 0;
                const i64 tz = lj < 0 ? -1 : lj >= n ? 1 : 0;
                const Terrain::Heights* tile = about[tz + 1][tx + 1];
                if (tile == nullptr) return false;
                value = (*tile)[static_cast<usize>((lj - tz * n) * n + (li - tx * n))];
                return !std::isnan(value);
            };
            Terrain::Heights& heights = made[c];
            for (i64 j = std::max(j0, cz * n); j <= std::min(j1, cz * n + n - 1); ++j) {
                i64 first = 0, last = 0;
                weights.span(j, first, last);
                for (i64 i = std::max({i0, cx * n, first}); i <= std::min({i1, cx * n + n - 1, last}); ++i) {
                    const float k = weights.weight(i, j);
                    if (k <= 0.0f) continue;
                    const usize at = static_cast<usize>((j - cz * n) * n + (i - cx * n));
                    const float h = source[at];
                    if (brush.op == BrushOp::hole) {
                        if (!std::isnan(h) && k >= 0.5f) {
                            if (heights.empty()) heights = source;
                            heights[at] = std::numeric_limits<float>::quiet_NaN();
                        }
                        continue;
                    }
                    // A hole stays one under every other brush but fill, which fills only holes.
                    if (std::isnan(h) != (brush.op == BrushOp::fill)) continue;
                    float next = h;
                    switch (brush.op) {
                    case BrushOp::hole: break; // (above)
                    case BrushOp::fill: next = fill_to; break;
                    case BrushOp::raise: next = h + brush.strength * k; break;
                    case BrushOp::lower: next = h - brush.strength * k; break;
                    case BrushOp::flatten:
                        next = h + (brush.height - h) * std::clamp(brush.strength * k, 0.0f, 1.0f);
                        break;
                    case BrushOp::smooth: {
                        float sum = 0.0f;
                        float count = 0.0f;
                        for (i64 dj = -1; dj <= 1; ++dj) {
                            for (i64 di = -1; di <= 1; ++di) {
                                float v = 0.0f;
                                if (old(i - cx * n + di, j - cz * n + dj, v)) {
                                    sum += v;
                                    count += 1.0f;
                                }
                            }
                        }
                        const float average = count > 0.0f ? sum / count : h;
                        next = h + (average - h) * std::clamp(brush.strength * k, 0.0f, 1.0f);
                        break;
                    }
                    }
                    next = std::clamp(next, -k_max_terrain_height, k_max_terrain_height);
                    if (next == h) continue; // a tile nothing changes in is left as it is
                    if (heights.empty()) heights = source;
                    heights[at] = next;
                }
            }
        }
    });
    for (usize c = 0; c < cells.size(); ++c) {
        if (made[c].empty()) continue;
        *terrain.modify(cells[c]) = std::move(made[c]);
        changed.push_back(cells[c]);
    }
}

double DentStamp::reach() const {
    if (along < 2 || across < 2 || along > k_max_dent_stamp_side || across > k_max_dent_stamp_side ||
        offsets.size() != static_cast<usize>(along) * across || !(cell > 0.0) || !std::isfinite(cell) ||
        !std::isfinite(u0) || !std::isfinite(v0)) {
        return 0.0;
    }
    const double u1 = u0 + cell * static_cast<double>(along - 1), v1 = v0 + cell * static_cast<double>(across - 1);
    return std::sqrt(std::max(u0 * u0, u1 * u1) + std::max(v0 * v0, v1 * v1));
}

float DentStamp::at(double du, double dv, double span) const {
    // (Callers have checked reach() > 0.)
    const auto sample = [&](double u, double v) -> float {
        const double fi = (u - u0) / cell, fj = (v - v0) / cell;
        if (!(fi > -1.0) || !(fj > -1.0) || fi >= static_cast<double>(along) || fj >= static_cast<double>(across)) return 0.0f;
        const i64 i = static_cast<i64>(std::floor(fi)), j = static_cast<i64>(std::floor(fj));
        const float a = static_cast<float>(fi - static_cast<double>(i)), b = static_cast<float>(fj - static_cast<double>(j));
        const auto get = [&](i64 x, i64 y) -> float {
            if (x < 0 || y < 0 || x >= static_cast<i64>(along) || y >= static_cast<i64>(across)) return 0.0f;
            const float o = offsets[static_cast<usize>(y) * along + static_cast<usize>(x)];
            return std::isfinite(o) ? o : 0.0f;
        };
        const float top = get(i, j) * (1.0f - a) + get(i + 1, j) * a;
        const float bottom = get(i, j + 1) * (1.0f - a) + get(i + 1, j + 1) * a;
        return top * (1.0f - b) + bottom * b;
    };
    // Taps a cell apart at most over the span, up to 8 a side (a ground sample 8 cells wide and more
    // holds a print's outline only, which 8 taps a side give).
    const double wide = std::isfinite(span) ? std::max(span, 0.0) : 0.0;
    const i64 taps = std::clamp<i64>(static_cast<i64>(std::ceil(wide / cell)), 1, 8);
    if (taps == 1) return sample(du, dv);
    float sum = 0.0f;
    for (i64 y = 0; y < taps; ++y) {
        for (i64 x = 0; x < taps; ++x) {
            const double fu = (static_cast<double>(x) + 0.5) / static_cast<double>(taps) - 0.5;
            const double fv = (static_cast<double>(y) + 0.5) / static_cast<double>(taps) - 0.5;
            sum += sample(du + fu * wide, dv + fv * wide);
        }
    }
    return sum / static_cast<float>(taps * taps);
}

double dent_reach(const Dent& dent) {
    if (dent.stamp != nullptr) {
        const double reach = dent.stamp->reach();
        return reach <= k_max_dent_reach ? reach : 0.0;
    }
    if (!(dent.radius > 0.0) || !std::isfinite(dent.radius)) return 0.0;
    const double stretch = std::isfinite(dent.stretch) ? std::max(1.0, static_cast<double>(dent.stretch)) : 1.0;
    const double reach = 1.5 * dent.radius * stretch;
    return reach <= k_max_dent_reach ? reach : 0.0; // (past it: not a dent, and the sample numbers would overflow)
}

float dent_offset(const Dent& dent, double du, double dv, double span) {
    if (dent.stamp != nullptr) return dent.stamp->reach() > 0.0 ? dent.stamp->at(du, dv, span) : 0.0f;
    if (!(dent.radius > 0.0) || !std::isfinite(dent.radius) || !std::isfinite(dent.depth)) return 0.0f;
    const double stretch = std::isfinite(dent.stretch) ? std::max(1.0, static_cast<double>(dent.stretch)) : 1.0;
    const double a = du / (dent.radius * stretch);
    const double b = dv / dent.radius;
    const double e = std::sqrt(a * a + b * b);
    if (e < 1.0) {
        const double q = 1.0 - e * e;
        return static_cast<float>(-dent.depth * q * q); // a smooth bowl, flat at its edge
    }
    if (e < 1.5) {
        const double t = (e - 1.25) / 0.25; // -1 to 1 across the rim
        const double rim = std::isfinite(dent.rim) ? std::clamp(static_cast<double>(dent.rim), 0.0, 1.0) : 0.0;
        const double bump = 1.0 - t * t;
        return static_cast<float>(dent.depth * rim * bump * bump);
    }
    return 0.0f;
}

void apply_dent(Terrain& terrain, const Dent& dent, double x, double z, std::vector<CellCoord>& changed,
                const std::function<void(CellCoord)>& before) {
    const double reach = dent_reach(dent);
    if (terrain.empty() || !(reach > 0.0) || !std::isfinite(x) || !std::isfinite(z) || std::fabs(x) > 1e12 ||
        std::fabs(z) > 1e12 || !std::isfinite(dent.depth) || !std::isfinite(dent.yaw)) {
        return;
    }
    const double s = terrain.spacing();
    const i64 n = terrain.samples();
    const double cu = std::cos(static_cast<double>(dent.yaw)), su = std::sin(static_cast<double>(dent.yaw));
    // The turned ellipse's bounds (rim included); a stamp's: its reach each way.
    double ex = reach, ez = reach;
    if (dent.stamp == nullptr) {
        const double stretch = reach / (1.5 * dent.radius);
        ex = 1.5 * dent.radius * std::sqrt(stretch * stretch * cu * cu + su * su);
        ez = 1.5 * dent.radius * std::sqrt(stretch * stretch * su * su + cu * cu);
    }
    const i64 i0 = static_cast<i64>(std::ceil((x - ex) / s)), i1 = static_cast<i64>(std::floor((x + ex) / s));
    const i64 j0 = static_cast<i64>(std::ceil((z - ez) / s)), j1 = static_cast<i64>(std::floor((z + ez) / s));
    if (i1 < i0 || j1 < j0) return;
    for (i64 cz = floor_div(j0, n); cz <= floor_div(j1, n); ++cz) {
        for (i64 cx = floor_div(i0, n); cx <= floor_div(i1, n); ++cx) {
            if (!in_i32(cx) || !in_i32(cz)) continue;
            const CellCoord cell{static_cast<i32>(cx), static_cast<i32>(cz)};
            const Terrain::Heights* source = terrain.find(cell);
            if (source == nullptr) continue;
            Terrain::Heights* heights = nullptr; // modified only once a sample changes
            for (i64 j = std::max(j0, cz * n); j <= std::min(j1, cz * n + n - 1); ++j) {
                for (i64 i = std::max(i0, cx * n); i <= std::min(i1, cx * n + n - 1); ++i) {
                    const double dx = static_cast<double>(i) * s - x;
                    const double dz = static_cast<double>(j) * s - z;
                    const float off = dent_offset(dent, dx * cu + dz * su, dz * cu - dx * su, s);
                    if (off == 0.0f) continue;
                    const usize at = static_cast<usize>((j - cz * n) * n + (i - cx * n));
                    const float h = heights != nullptr ? (*heights)[at] : (*source)[at];
                    if (std::isnan(h)) continue; // a hole: no ground to press
                    const float next = std::clamp(h + off, -k_max_terrain_height, k_max_terrain_height);
                    if (next == h) continue;
                    if (heights == nullptr) {
                        if (before) before(cell);
                        heights = terrain.modify(cell);
                        changed.push_back(cell);
                    }
                    (*heights)[at] = next;
                }
            }
        }
    }
}

std::vector<GroundPoint> brush_dabs(const Brush& brush, std::span<const GroundPoint> points, usize max_dabs) {
    std::vector<GroundPoint> out;
    if (points.empty()) return out;
    const double step = std::max(brush.radius * 0.25, 1e-3);
    out.push_back(points[0]);
    for (usize k = 1; k < points.size(); ++k) {
        const GroundPoint a = points[k - 1];
        const GroundPoint b = points[k];
        const double d = std::hypot(b.x - a.x, b.z - a.z);
        const double parts = std::min(std::ceil(d / step), 65536.0);
        const i64 count = static_cast<i64>(parts);
        if (out.size() + static_cast<usize>(std::max<i64>(count, 1)) > max_dabs) {
            out.resize(max_dabs + 1, b); // over the limit: the caller refuses it
            return out;
        }
        for (i64 p = 1; p <= count; ++p) {
            const double t = static_cast<double>(p) / static_cast<double>(count);
            out.push_back({a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t});
        }
        if (count == 0) out.push_back(b);
    }
    return out;
}

} // namespace giant::world
