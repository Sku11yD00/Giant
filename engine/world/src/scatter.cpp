#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"

#include "scatter_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <tuple>
#include <unordered_map>

namespace giant::world {

namespace {

using namespace scatter_detail;

// The grid squares (spacing a side) a cell overlaps, on one axis.
struct Span {
    i64 first = 0;
    i64 last = -1;
};
Span squares(i32 cell, double spacing) {
    const double lo = cell * k_cell_size;
    return {static_cast<i64>(std::floor(lo / spacing)), static_cast<i64>(std::floor((lo + k_cell_size) / spacing))};
}

} // namespace

std::optional<Vec3> ground_normal(const Terrain& terrain, double x, double z, double step) {
    const std::optional<double> centre = terrain.height_at(x, z);
    if (!centre) return std::nullopt;
    // A central difference; one-sided where the ground stops on one side.
    const auto slope = [&](std::optional<double> lo, std::optional<double> hi) {
        if (lo && hi) return (*hi - *lo) / (2.0 * step);
        if (hi) return (*hi - *centre) / step;
        if (lo) return (*centre - *lo) / step;
        return 0.0;
    };
    const double sx = slope(terrain.height_at(x - step, z), terrain.height_at(x + step, z));
    const double sz = slope(terrain.height_at(x, z - step), terrain.height_at(x, z + step));
    const double length = std::sqrt(sx * sx + 1.0 + sz * sz);
    return Vec3{static_cast<float>(-sx / length), static_cast<float>(1.0 / length), static_cast<float>(-sz / length)};
}

usize scatter_candidates(const ScatterLayer& layer, CellCoord cell) {
    const auto count = [&](float spacing) -> usize {
        if (!(spacing >= k_min_scatter_spacing)) return 0;
        const Span x = squares(cell.x, spacing), z = squares(cell.z, spacing);
        return static_cast<usize>(x.last - x.first + 1) * static_cast<usize>(z.last - z.first + 1);
    };
    if (layer.dense) return 0; // grown on the GPU, not placed
    if (!layer.graph) return count(layer.spacing);
    usize sum = 0; // each sample node's, over the cell
    for (const ScatterNode& n : layer.graph->nodes) {
        if (n.op == ScatterOp::sample || n.op == ScatterOp::paint) sum += count(n.spacing);
    }
    return sum;
}

namespace {

// Calls `each(x, z, ground, normal, item, h4, h5)` for every point of the layer whose square
// lies over [x0, x1] x [z0, z1] and that its own rules keep (density, clumps, area, outline,
// ground), in a fixed order (the item's index, and two hashes for what varies from one to the
// next); `each` decides which of them it takes. Not the layer's avoid rules.
template <typename Each>
void for_points(const ScatterLayer& layer, const Terrain& terrain, double x0, double z0, double x1, double z1,
                const Each& each, bool hidden_too = false) {
    if ((!layer.visible && !hidden_too) || layer.dense || layer.items.empty()) return; // (dense: the GPU grows it)
    if (!(layer.spacing >= k_min_scatter_spacing) || !(layer.density > 0.0f)) return;
    double total_weight = 0.0;
    for (const ScatterItem& item : layer.items) total_weight += std::max(0.0f, item.weight);
    if (!(total_weight > 0.0)) return;
    const double s = layer.spacing;
    const double jitter = std::clamp(static_cast<double>(layer.jitter), 0.0, 1.0);
    const double step = terrain.spacing();
    const double min_cos = std::cos(static_cast<double>(layer.slope_max) * k_pi / 180.0) - 1e-9;
    const double max_cos = std::cos(static_cast<double>(layer.slope_min) * k_pi / 180.0) + 1e-9;
    const bool outlined = layer.outline.size() >= 3;
    double ox0 = 0.0, oz0 = 0.0, ox1 = 0.0, oz1 = 0.0; // the outline's bounds, looked at first
    if (outlined) {
        ox0 = ox1 = layer.outline[0].x;
        oz0 = oz1 = layer.outline[0].z;
        for (const GroundPoint& p : layer.outline) {
            ox0 = std::min(ox0, p.x), ox1 = std::max(ox1, p.x), oz0 = std::min(oz0, p.z), oz1 = std::max(oz1, p.z);
        }
    }
    const DabsNear erased(layer.erase, Box{x0, z0, x1, z1});
    // One square more each side: a point on a square's edge can round into the next.
    const i64 gx0 = static_cast<i64>(std::floor(x0 / s)) - 1, gx1 = static_cast<i64>(std::floor(x1 / s)) + 1;
    const i64 gz0 = static_cast<i64>(std::floor(z0 / s)) - 1, gz1 = static_cast<i64>(std::floor(z1 / s)) + 1;
    for (i64 gz = gz0; gz <= gz1; ++gz) {
        for (i64 gx = gx0; gx <= gx1; ++gx) {
            const u64 h0 = point_hash(layer.seed, gx, gz, 0);
            const u64 h1 = mix(h0);
            const u64 h2 = mix(h1);
            const u64 h3 = mix(h2);
            const u64 h4 = mix(h3);
            const u64 h5 = mix(h4);
            const double x = (static_cast<double>(gx) + 0.5 + (unit(h0) - 0.5) * jitter) * s;
            const double z = (static_cast<double>(gz) + 0.5 + (unit(h1) - 0.5) * jitter) * s;
            if (x < x0 || x > x1 || z < z0 || z > z1) continue;
            if (layer.area && (x < layer.area->from_x || x > layer.area->to_x || z < layer.area->from_z ||
                               z > layer.area->to_z)) {
                continue;
            }
            if (outlined && (x < ox0 || x > ox1 || z < oz0 || z > oz1 || !inside_outline(layer.outline, x, z))) continue;
            if (erased.holds(x, z)) continue;
            double keep = layer.density;
            if (layer.clump_size > 0.0f && layer.clumping > 0.0f) {
                const double n = smoothstep(0.35, 0.65, clump_noise(layer.seed, x, z, layer.clump_size));
                keep *= 1.0 - layer.clumping + layer.clumping * n;
            }
            if (unit(h2) >= keep) continue;
            const std::optional<double> ground = terrain.height_at(x, z);
            if (!ground || *ground < layer.height_min || *ground > layer.height_max) continue;
            const std::optional<Vec3> normal = ground_normal(terrain, x, z, step);
            if (!normal || normal->y < min_cos || normal->y > max_cos) continue;
            // The item, by weight.
            double pick = unit(h3) * total_weight;
            u32 index = 0;
            for (; index + 1 < layer.items.size(); ++index) {
                pick -= std::max(0.0f, layer.items[index].weight);
                if (pick < 0.0) break;
            }
            each(x, z, *ground, *normal, index, h4, h5);
        }
    }
}

// The points of one avoided layer near a cell, binned in squares as wide as the distance kept
// from them over the cell and that distance round it, so a candidate looks at the 3x3 squares
// round it only.
struct AvoidGrid {
    double x0 = 0.0, z0 = 0.0, bin = 1.0, d2 = 0.0;
    i64 side = 0;
    std::vector<u32> head; // per bin: the first point's index + 1 (0: none)
    struct Point {
        double x, z;
        u32 next; // + 1
    };
    std::vector<Point> points;
    bool near(double x, double z) const {
        const i64 bx = static_cast<i64>(std::floor((x - x0) / bin)), bz = static_cast<i64>(std::floor((z - z0) / bin));
        for (i64 j = std::max<i64>(bz - 1, 0); j <= std::min<i64>(bz + 1, side - 1); ++j) {
            for (i64 i = std::max<i64>(bx - 1, 0); i <= std::min<i64>(bx + 1, side - 1); ++i) {
                for (u32 k = head[static_cast<usize>(j * side + i)]; k != 0; k = points[k - 1].next) {
                    const Point& p = points[k - 1];
                    const double dx = p.x - x, dz = p.z - z;
                    if (dx * dx + dz * dz < d2) return true;
                }
            }
        }
        return false;
    }
};

// What a layer keeps clear of near a cell: a grid for each of its avoid rules.
struct Avoided {
    std::vector<AvoidGrid> grids;
    bool near(double x, double z) const {
        for (const AvoidGrid& g : grids) {
            if (g.near(x, z)) return true;
        }
        return false;
    }
};

} // namespace

void scatter_detail::layer_points_in(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain,
                                     const Box& box, std::vector<GroundXZ>& out, const ScatterFeatures* features) {
    const ScatterLayer& layer = layers[index];
    const PathClearing clear(layer, features, box);
    if (layer.graph) {
        std::vector<Placement> placed;
        graph_placements(layers, index, terrain, box, placed, features);
        for (const Placement& p : placed) {
            if (p.baked || !clear.holds(p.x, p.z)) out.push_back({p.x, p.z});
        }
        return;
    }
    for_points(
        layer, terrain, box.x0, box.z0, box.x1, box.z1,
        [&](double x, double z, double, const Vec3&, u32, u64, u64) {
            if (!clear.holds(x, z)) out.push_back({x, z});
        },
        true);
}

namespace {

// A hidden layer is avoided all the same (hiding one to look under it moves nothing else).
Avoided avoided_near(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, CellCoord cell,
                     const ScatterFeatures* features) {
    Avoided out;
    const ScatterLayer& layer = layers[index];
    std::vector<GroundXZ> near;
    for (const ScatterAvoid& a : layer.avoid) {
        // Only a layer before this one that avoids nothing itself (check_scatter_layers keeps it so).
        usize other = 0;
        while (other < index && layers[other].name != a.layer) ++other;
        if (other >= index || scatter_layer_avoids_others(layers[other]) || !(a.distance > 0.0f)) continue;
        const double d = a.distance;
        AvoidGrid g;
        // Bins at least the distance wide (the 3x3 look-up holds), and at least the avoided layer's
        // spacing (a tiny distance makes no huge grid: at most about 260 a side).
        g.bin = std::max(d, static_cast<double>(scatter_layer_spacing(layers[other])));
        g.d2 = d * d;
        g.x0 = cell.x * k_cell_size - d;
        g.z0 = cell.z * k_cell_size - d;
        g.side = static_cast<i64>(std::ceil((k_cell_size + 2.0 * d) / g.bin)) + 1;
        g.head.assign(static_cast<usize>(g.side * g.side), 0);
        near.clear();
        layer_points_in(layers, other, terrain,
                        Box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size,
                            (cell.z + 1) * k_cell_size}
                            .grown(d),
                        near, features);
        for (const GroundXZ& p : near) {
            const i64 bx = std::clamp<i64>(static_cast<i64>(std::floor((p.x - g.x0) / g.bin)), 0, g.side - 1);
            const i64 bz = std::clamp<i64>(static_cast<i64>(std::floor((p.z - g.z0) / g.bin)), 0, g.side - 1);
            u32& head = g.head[static_cast<usize>(bz * g.side + bx)];
            g.points.push_back({p.x, p.z, head});
            head = static_cast<u32>(g.points.size());
        }
        if (!g.points.empty()) out.grids.push_back(std::move(g));
    }
    return out;
}

float scale_of(const ScatterItem& item, u64 h4) {
    return item.scale_min + (item.scale_max - item.scale_min) * static_cast<float>(unit(h4));
}

// Calls `each(placement)` for every placement of layer `index` in the cell, in a fixed order: its
// graph's, or its own rules' with none within its avoid rules' distances of the layers it avoids.
// scatter_cell and scatter_canopy walk the same points.
template <typename Each>
void for_placements(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, CellCoord cell,
                    const ScatterFeatures* features, const Each& each) {
    const ScatterLayer& layer = layers[index];
    if (!layer.visible || layer.dense || layer.items.empty()) return;
    const Box box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size};
    const PathClearing clear(layer, features, box);
    if (layer.graph) {
        std::vector<Placement> placed;
        graph_placements(layers, index, terrain, box, placed, features);
        for (const Placement& p : placed) {
            if (cell_of({p.x, 0.0, p.z}) == cell && (p.baked || !clear.holds(p.x, p.z))) each(p); // (not another cell's)
        }
        return;
    }
    const Avoided avoided = avoided_near(layers, index, terrain, cell, features);
    for_points(layer, terrain, box.x0, box.z0, box.x1, box.z1,
               [&](double x, double z, double ground, const Vec3& normal, u32 item, u64 h4, u64 h5) {
                   if (!(cell_of({x, 0.0, z}) == cell)) return; // another cell's
                   if (avoided.near(x, z) || clear.holds(x, z)) return;
                   const ScatterItem& it = layer.items[item];
                   each(Placement{x, z, ground, normal, item, scale_of(it, h4),
                                  static_cast<float>(unit(h5) * 2.0 * k_pi), it.align, it.sink});
               });
}

} // namespace

void scatter_cell(std::span<const ScatterLayer> layers, u32 layer_index, const Terrain& terrain, CellCoord cell,
                  std::vector<ScatterPoint>& out, const ScatterFeatures* features) {
    if (terrain.find(cell) == nullptr || layer_index >= layers.size()) return;
    for_placements(layers, layer_index, terrain, cell, features, [&](const Placement& at) {
        const float scale = at.scale;
        const Quat yaw = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, at.yaw);
        Quat tilt{};
        const Vec3& normal = at.normal;
        const Vec3 axis{normal.z, 0.0f, -normal.x}; // up x normal
        const float sine = std::sqrt(axis.x * axis.x + axis.z * axis.z);
        if (at.align > 0.0f && sine > 1e-6f) {
            const float angle = std::atan2(sine, normal.y) * at.align;
            tilt = quat_from_axis_angle({axis.x / sine, 0.0f, axis.z / sine}, angle);
        }
        ScatterPoint p;
        p.layer = layer_index;
        p.item = at.item;
        p.transform.position = {at.x, at.ground - static_cast<double>(at.sink * scale), at.z};
        p.transform.rotation = normalize(tilt * yaw);
        p.transform.scale = {scale, scale, scale};
        out.push_back(p);
    });
}

void scatter_frozen(std::span<const ScatterLayer> layers, const Terrain& terrain, CellCoord cell,
                    const ScatterFeatures& before, const ScatterFeatures& after, std::vector<ScatterFrozen>& out,
                    const std::vector<bool>* only) {
    if (terrain.find(cell) == nullptr) return;
    const Box box{cell.x * k_cell_size, cell.z * k_cell_size, (cell.x + 1) * k_cell_size, (cell.z + 1) * k_cell_size};
    const auto order = [](const Placement& a, const Placement& b) {
        return std::tie(a.x, a.z, a.item, a.scale, a.yaw, a.align, a.sink) <
               std::tie(b.x, b.z, b.item, b.scale, b.yaw, b.align, b.sink);
    };
    std::vector<Placement> was, now, gone;
    for (usize l = 0; l < layers.size(); ++l) {
        const ScatterLayer& layer = layers[l];
        // (Hidden ones too: their along nodes leave the stretch to its frozen things all the same.)
        if (!layer.graph || layer.dense || layer.items.empty() || (only != nullptr && !(*only)[l])) continue;
        was.clear();
        now.clear();
        gone.clear();
        graph_placements(layers, l, terrain, box, was, &before);
        graph_placements(layers, l, terrain, box, now, &after);
        // (In the cell as placements are: its far edges the next cell's.)
        const auto other = [&](const Placement& p) { return !(cell_of({p.x, 0.0, p.z}) == cell); };
        std::erase_if(was, other);
        std::erase_if(now, other);
        std::sort(was.begin(), was.end(), order);
        std::sort(now.begin(), now.end(), order);
        std::set_difference(was.begin(), was.end(), now.begin(), now.end(), std::back_inserter(gone), order);
        for (const Placement& p : gone) {
            out.push_back({static_cast<u32>(l), p.item, p.x, p.z, p.scale, p.yaw, p.align, p.sink});
        }
    }
}

Canopy scatter_canopy(std::span<const ScatterLayer> layers, std::span<const std::vector<ScatterShape>> shapes,
                      const Terrain& terrain, CellCoord cell, const ScatterFeatures* features) {
    Canopy out;
    struct Sum {
        double cover = 0.0, ground = 0.0, height = 0.0;
        double r = 0.0, g = 0.0, b = 0.0;
        double stays = 0.0, grass = 0.0;
    };
    std::array<Sum, k_canopy_columns * k_canopy_columns> sums{};
    const double x0 = cell.x * k_cell_size, z0 = cell.z * k_cell_size;
    const double square_area = k_canopy_square * k_canopy_square;
    const i32 last = static_cast<i32>(k_canopy_columns) - 1;
    for (usize l = 0; l < layers.size() && l < shapes.size(); ++l) {
        if (layers[l].draw_distance > 0.0f) continue; // (drawn near only: none in the far scatter)
        const std::vector<ScatterShape>& of = shapes[l];
        for_placements(layers, l, terrain, cell, features, [&](const Placement& at) {
            if (at.item >= of.size()) return;
            const ScatterShape& shape = of[at.item];
            const double x = at.x, z = at.z, ground = at.ground;
            const double scale = static_cast<double>(at.scale);
            const double height = (static_cast<double>(shape.height) - static_cast<double>(at.sink)) * scale;
            const double radius = static_cast<double>(shape.radius) * scale;
            if (!(height >= k_canopy_min_height) || !(radius > 0.0) || !(shape.coverage > 0.0f)) return;
            if (!std::isfinite(height) || !std::isfinite(radius)) return;
            ++out.points;
            // Its footprint as a square of the same area, shared among the squares it lies over
            // (what reaches past the cell's edge is clipped).
            const double half = radius * 0.88622692545275801; // sqrt(pi) / 2
            const double ax = x - half - x0, bx = x + half - x0, az = z - half - z0, bz = z + half - z0;
            const i32 i0 = std::clamp(static_cast<i32>(std::floor(ax / k_canopy_square)), 0, last);
            const i32 i1 = std::clamp(static_cast<i32>(std::floor(bx / k_canopy_square)), 0, last);
            const i32 j0 = std::clamp(static_cast<i32>(std::floor(az / k_canopy_square)), 0, last);
            const i32 j1 = std::clamp(static_cast<i32>(std::floor(bz / k_canopy_square)), 0, last);
            for (i32 j = j0; j <= j1; ++j) {
                const double lz = std::min(bz, (j + 1) * k_canopy_square) - std::max(az, j * k_canopy_square);
                if (!(lz > 0.0)) continue;
                for (i32 i = i0; i <= i1; ++i) {
                    const double lx = std::min(bx, (i + 1) * k_canopy_square) - std::max(ax, i * k_canopy_square);
                    if (!(lx > 0.0)) continue;
                    const double w = lx * lz / square_area * static_cast<double>(shape.coverage);
                    Sum& sum = sums[static_cast<usize>(j) * k_canopy_columns + static_cast<usize>(i)];
                    sum.cover += w;
                    sum.ground += ground * w;
                    sum.height += height * w;
                    sum.r += static_cast<double>(shape.color.x) * w;
                    sum.g += static_cast<double>(shape.color.y) * w;
                    sum.b += static_cast<double>(shape.color.z) * w;
                    sum.stays += static_cast<double>(shape.stays) * w;
                    sum.grass += static_cast<double>(shape.grass) * w;
                }
            }
        });
    }
    for (usize k = 0; k < sums.size(); ++k) {
        const Sum& sum = sums[k];
        if (!(sum.cover > 0.0)) continue;
        CanopyColumn& c = out.columns[k];
        const double inv = 1.0 / sum.cover;
        c.ground = static_cast<float>(sum.ground * inv);
        c.height = static_cast<float>(sum.height * inv);
        c.color = {static_cast<float>(sum.r * inv), static_cast<float>(sum.g * inv), static_cast<float>(sum.b * inv)};
        c.cover = static_cast<float>(std::min(sum.cover, 1.0));
        c.stays = static_cast<float>(sum.stays * inv);
        c.grass = static_cast<float>(sum.grass * inv);
    }
    return out;
}

bool Canopy::empty() const {
    for (const CanopyColumn& c : columns) {
        if (c.cover > 0.0f) return false;
    }
    return true;
}

std::vector<ScatterDab> stroke_dabs(std::span<const GroundPoint> path, float radius) {
    std::vector<ScatterDab> out;
    if (path.empty() || !(radius > 0.0f) || !std::isfinite(radius)) return out;
    for (const GroundPoint& p : path) {
        if (!std::isfinite(p.x) || !std::isfinite(p.z)) return out;
    }
    const double step = 0.5 * static_cast<double>(radius);
    out.push_back({path[0].x, path[0].z, radius});
    for (usize i = 1; i < path.size(); ++i) {
        const GroundPoint& a = path[i - 1];
        const GroundPoint& b = path[i];
        const double length = std::hypot(b.x - a.x, b.z - a.z);
        // (A huge stroke is cut short at the dabs a list can hold: check_scatter_dabs then refuses it.)
        const usize steps = static_cast<usize>(std::min(std::ceil(length / step), double{k_max_scatter_dabs}));
        for (usize k = 1; k <= steps && out.size() <= k_max_scatter_dabs; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(steps);
            out.push_back({a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t, radius});
        }
    }
    return out;
}

usize add_dabs(std::vector<ScatterDab>& dabs, std::span<const ScatterDab> stroke) {
    if (stroke.empty()) return 0;
    // Covered: inside one there, but for a thousandth of its radius (a stroke gone over again, either
    // way, adds nothing; one a little aside adds its dabs, which reach past the old). A dab covering
    // another holds its middle, so only the dabs binned where it stands are looked at: the old ones
    // reaching the stroke, and the stroke's own as they are added (by a grid of their radius).
    Box box{stroke[0].x, stroke[0].z, stroke[0].x, stroke[0].z};
    double most = 0.0;
    for (const ScatterDab& d : stroke) {
        box = {std::min(box.x0, d.x), std::min(box.z0, d.z), std::max(box.x1, d.x), std::max(box.z1, d.z)};
        most = std::max(most, static_cast<double>(d.radius));
    }
    const DabsNear old(dabs, box);
    const double cell = std::max(most, 1e-3);
    std::unordered_map<u64, std::vector<u32>> fresh; // the stroke's added dabs, by their cell
    const auto key = [&](double x, double z) {
        const i64 cx = static_cast<i64>(std::floor(x / cell)), cz = static_cast<i64>(std::floor(z / cell));
        return (static_cast<u64>(cx) << 32) ^ (static_cast<u64>(cz) & 0xFFFFFFFFu);
    };
    const usize was = dabs.size();
    usize added = 0;
    for (const ScatterDab& d : stroke) {
        const auto covers = [&](const ScatterDab& e) {
            const double reach = static_cast<double>(e.radius) - 0.999 * static_cast<double>(d.radius);
            const double dx = d.x - e.x, dz = d.z - e.z;
            return reach >= 0.0 && dx * dx + dz * dz <= reach * reach;
        };
        if (old.any_holding(d.x, d.z, covers)) continue;
        // (A stroke's dab covering another is within its radius, so in a cell next to it.)
        const i64 cx = static_cast<i64>(std::floor(d.x / cell)), cz = static_cast<i64>(std::floor(d.z / cell));
        bool covered = false;
        for (i64 z = cz - 1; z <= cz + 1 && !covered; ++z) {
            for (i64 x = cx - 1; x <= cx + 1 && !covered; ++x) {
                const auto it = fresh.find((static_cast<u64>(x) << 32) ^ (static_cast<u64>(z) & 0xFFFFFFFFu));
                if (it == fresh.end()) continue;
                for (const u32 i : it->second) {
                    if (covers(dabs[i])) {
                        covered = true;
                        break;
                    }
                }
            }
        }
        if (covered) continue;
        fresh[key(d.x, d.z)].push_back(static_cast<u32>(was + added));
        dabs.push_back(d);
        ++added;
    }
    return added;
}

std::vector<usize> dabs_under(std::span<const ScatterDab> dabs, std::span<const ScatterDab> stroke) {
    std::vector<usize> out;
    if (stroke.empty() || dabs.empty()) return out;
    Box box{stroke[0].x, stroke[0].z, stroke[0].x, stroke[0].z};
    for (const ScatterDab& d : dabs) {
        box = {std::min(box.x0, d.x), std::min(box.z0, d.z), std::max(box.x1, d.x), std::max(box.z1, d.z)};
    }
    const DabsNear near(std::vector<ScatterDab>(stroke.begin(), stroke.end()), box);
    for (usize i = 0; i < dabs.size(); ++i) {
        if (near.holds(dabs[i].x, dabs[i].z)) out.push_back(i);
    }
    return out;
}

std::optional<std::string> check_scatter_dabs(std::span<const ScatterDab> dabs) {
    if (dabs.size() > k_max_scatter_dabs) return "at most " + std::to_string(k_max_scatter_dabs) + " brush dabs";
    for (const ScatterDab& d : dabs) {
        if (!std::isfinite(d.x) || !std::isfinite(d.z) || std::fabs(d.x) > 1e8 || std::fabs(d.z) > 1e8) {
            return "a brush dab is within 1e8 metres";
        }
        if (!std::isfinite(d.radius) || d.radius < k_min_scatter_dab_radius || d.radius > k_max_scatter_dab_radius) {
            return "a brush dab's radius is 0.1 to 256 metres";
        }
    }
    return std::nullopt;
}

std::optional<std::string> check_scatter_layer(const ScatterLayer& l, std::span<const ScatterSubgraph> graphs) {
    const auto range = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    if (l.name.empty() || l.name.size() > k_max_name_bytes) return "a layer's name is 1 to 128 bytes";
    if (l.items.empty() || l.items.size() > k_max_scatter_items) {
        return "a layer has 1 to " + std::to_string(k_max_scatter_items) + " items";
    }
    if (!range(l.spacing, k_min_scatter_spacing, k_max_scatter_spacing)) return "spacing is 0.25 to 1000 metres";
    if (!range(l.density, 0.0f, 1.0f) || !range(l.jitter, 0.0f, 1.0f) || !range(l.clumping, 0.0f, 1.0f)) {
        return "density, jitter and clumping are 0 to 1";
    }
    if (!(l.clump_size == 0.0f || range(l.clump_size, 1.0f, 100000.0f))) {
        return "clump_size is 0 (no clumps) or 1 to 100000 metres";
    }
    if (!range(l.height_min, -k_max_terrain_height, k_max_terrain_height) ||
        !range(l.height_max, -k_max_terrain_height, k_max_terrain_height) || l.height_min > l.height_max) {
        return "height_min and height_max are -10000 to 10000 metres, min first";
    }
    if (!range(l.slope_min, 0.0f, 90.0f) || !range(l.slope_max, 0.0f, 90.0f) || l.slope_min > l.slope_max) {
        return "slope_min and slope_max are 0 to 90 degrees, min first";
    }
    if (l.area) {
        const ScatterArea& a = *l.area;
        for (const double v : {a.from_x, a.from_z, a.to_x, a.to_z}) {
            if (!std::isfinite(v) || std::fabs(v) > 1e8) return "an area's corners are within 1e8 metres";
        }
        if (a.from_x > a.to_x || a.from_z > a.to_z) return "an area's `from` is its lowest x and z";
    }
    if (!l.outline.empty() && (l.outline.size() < 3 || l.outline.size() > k_max_scatter_outline)) {
        return "an outline is 3 to " + std::to_string(k_max_scatter_outline) + " points (or none)";
    }
    for (const GroundPoint& p : l.outline) {
        if (!std::isfinite(p.x) || !std::isfinite(p.z) || std::fabs(p.x) > 1e8 || std::fabs(p.z) > 1e8) {
            return "an outline's points are within 1e8 metres";
        }
    }
    if (l.graph) {
        if (l.area || !l.outline.empty() || !l.avoid.empty()) {
            return "a layer with a graph places by its nodes: give its area, outline and avoid rules as area, "
                   "outline and avoid_layer nodes";
        }
        if (auto bad = check_written_scatter_graph(*l.graph)) return "its graph: " + *bad;
        if (has_subgraph_nodes(*l.graph)) {
            ScatterGraph flat;
            if (auto bad = expand_scatter_graph(*l.graph, graphs, flat)) return "its graph: " + *bad;
            if (auto bad = check_scatter_graph(flat, l.items.size())) return "its graph, its subgraphs expanded: " + *bad;
        } else if (auto bad = check_scatter_graph(*l.graph, l.items.size())) {
            return "its graph: " + *bad;
        }
    }
    if (auto bad = check_scatter_dabs(l.erase)) return "erase: " + *bad;
    if (l.draw_distance != 0.0f && !range(l.draw_distance, k_min_scatter_draw_distance, k_max_scatter_draw_distance)) {
        return "draw_distance is 0 (as far as placed) or 32 to 20000 metres";
    }
    if (l.dense && l.draw_distance != 0.0f) return "a dense layer grows out to its reach: no draw_distance";
    if (l.dense) {
        if (l.graph || !l.avoid.empty()) {
            return "a dense layer grows about the camera by its own rules: no graph or avoid (area, outline and "
                   "erased dabs hold it)";
        }
        if (!range(l.reach, k_min_dense_reach, k_max_dense_reach)) return "a dense layer's reach is 1 to 256 metres";
        for (const ScatterItem& i : l.items) {
            if (i.shape == Shape::kit || i.tree) return "a dense layer's items are meshes or built-in shapes (no kits or trees)";
        }
    }
    if (l.avoid.size() > k_max_scatter_avoid) return "a layer avoids at most " + std::to_string(k_max_scatter_avoid) + " others";
    for (const ScatterAvoid& a : l.avoid) {
        if (a.layer.empty() || a.layer.size() > k_max_name_bytes) return "an avoid rule names a layer (1 to 128 bytes)";
        if (!range(a.distance, 0.01f, k_max_scatter_avoid_distance)) return "an avoid rule's distance is 0.01 to 32 metres";
        if (a.layer == l.name) return "a layer cannot avoid itself (its spacing and jitter keep its points apart)";
        if (std::count_if(l.avoid.begin(), l.avoid.end(), [&](const ScatterAvoid& b) { return b.layer == a.layer; }) > 1) {
            return "a layer avoids \"" + a.layer + "\" twice: one rule a layer";
        }
    }
    for (const ScatterItem& i : l.items) {
        if (i.shape == Shape::decal || i.shape == Shape::cloth || i.shape == Shape::rope) return "items are cube, sphere, plane, mesh or kit";
        if (i.shape == Shape::mesh && (i.mesh.empty() || i.mesh.size() > k_max_mesh_path_bytes)) {
            return "a mesh item names its file (at most 1024 bytes)";
        }
        if (i.shape == Shape::kit && (i.kit.empty() || i.kit.size() > k_max_name_bytes)) {
            return "a kit item names its kit (at most 128 bytes)";
        }
        if ((i.shape != Shape::mesh && !i.mesh.empty()) || (i.shape != Shape::kit && !i.kit.empty())) {
            return "only a mesh item names a mesh, and only a kit item a kit";
        }
        if (!range(i.weight, 1e-6f, 1e6f)) return "an item's weight is above 0, at most 1000000";
        if (!range(i.scale_min, 0.0001f, 10000.0f) || !range(i.scale_max, 0.0001f, 10000.0f) ||
            i.scale_min > i.scale_max) {
            return "an item's scale_min and scale_max are 0.0001 to 10000, min first";
        }
        if (!range(i.align, 0.0f, 1.0f)) return "an item's align is 0 to 1";
        if (!range(i.sink, -1000.0f, 1000.0f)) return "an item's sink is -1000 to 1000 metres";
        if (i.tree) {
            const ScatterTree& t = *i.tree;
            if (!range(t.trunk_radius, 0.01f, 100.0f) || !range(t.height, 0.1f, 1000.0f) ||
                t.height < 2.0f * t.trunk_radius) {
                return "a tree's trunk_radius is 0.01 to 100 m, its height 0.1 to 1000 m and at least twice the radius";
            }
            if (!range(t.strength, 0.0f, 1e9f)) return "a tree's strength is 0 to 1000000000 N s";
            if (!range(t.snap, 0.0f, k_max_tree_snap)) return "a tree's snap is 0 (never) to 1000 times its strength";
            if (!range(t.breaks, 0.0f, k_max_tree_snap)) return "a tree's breaks is 0 (never) to 1000 times a flat landing";
        }
        const Material& m = i.material;
        const auto colour = [&](const Vec3& c, float hi) { return range(c.x, 0, hi) && range(c.y, 0, hi) && range(c.z, 0, hi); };
        if (!colour(m.base_color, 1.0f) || !range(m.roughness, 0, 1) || !range(m.metallic, 0, 1) ||
            !colour(m.emissive, 1000.0f) || (m.through_color && !colour(*m.through_color, 4.0f))) {
            return "an item's material: base_color, roughness, metallic 0 to 1; emissive 0 to 1000; through_color 0 to 4";
        }
    }
    return std::nullopt;
}

namespace {

std::optional<std::string> check_layers_together(std::span<const ScatterLayer> layers) {
    // Layer `i` keeps `distance` from layer `name`'s points.
    const auto check = [&](usize i, const std::string& name, float distance) -> std::optional<std::string> {
        usize other = 0;
        while (other < layers.size() && layers[other].name != name) ++other;
        if (other == layers.size()) {
            return "layer \"" + layers[i].name + "\" avoids \"" + name + "\", which is not a layer";
        }
        if (layers[other].dense) {
            return "layer \"" + layers[i].name + "\" avoids \"" + name +
                   "\", which is dense: dense layers grow on the GPU and have no points to keep clear of";
        }

        if (other >= i) {
            return "layer \"" + layers[i].name + "\" avoids \"" + name +
                   "\", which does not come before it: a layer avoids only those before it";
        }
        if (distance > k_scatter_avoid_reach * scatter_layer_spacing(layers[other])) {
            return "layer \"" + layers[i].name + "\" avoids \"" + name + "\" by " + std::to_string(distance) +
                   " m: at most " + std::to_string(static_cast<int>(k_scatter_avoid_reach)) +
                   " times that layer's spacing (keeps each point's look-up short)";
        }
        if (scatter_layer_avoids_others(layers[other])) {
            return "layer \"" + layers[i].name + "\" avoids \"" + name +
                   "\", which avoids others itself: a layer avoided must avoid nothing";
        }
        return std::nullopt;
    };
    // The avoided layer's own reach adds to how far past a cell the ground is read.
    const auto reach = [&](usize i, const std::string& name, double from) -> std::optional<std::string> {
        for (const ScatterLayer& other : layers) {
            if (other.name != name) continue;
            const double total = from + scatter_layer_reach(other);
            if (total > static_cast<double>(k_max_scatter_graph_reach)) {
                return "layer \"" + layers[i].name + "\" reads points of \"" + name + "\" whose own graph looks further: " +
                       std::to_string(total) + " m past a cell in all, at most " +
                       std::to_string(static_cast<int>(k_max_scatter_graph_reach));
            }
            // Its graph is worked out over the cell grown by `from`: held to the same caps there.
            if (other.graph) {
                if (auto bad = check_scatter_graph(*other.graph, other.items.size(), from)) {
                    return "layer \"" + layers[i].name + "\" reads points of \"" + name + "\" " + std::to_string(from) +
                           " m past a cell, and that layer's graph is too heavy over so wide a ground: " + *bad;
                }
            }
        }
        return std::nullopt;
    };
    for (usize i = 0; i < layers.size(); ++i) {
        for (const ScatterAvoid& a : layers[i].avoid) {
            if (auto bad = check(i, a.layer, a.distance)) return bad;
            if (auto bad = reach(i, a.layer, static_cast<double>(a.distance))) return bad;
        }
        if (!layers[i].graph) continue;
        const std::vector<double> need = scatter_graph_reach(*layers[i].graph);
        for (usize k = 0; k < layers[i].graph->nodes.size(); ++k) {
            const ScatterNode& n = layers[i].graph->nodes[k];
            if (n.op != ScatterOp::avoid_layer || need[k] < 0.0) continue;
            if (auto bad = check(i, n.layer, n.distance)) return "node \"" + n.id + "\": " + *bad;
            if (auto bad = reach(i, n.layer, need[k] + static_cast<double>(n.distance))) return "node \"" + n.id + "\": " + *bad;
        }
    }
    return std::nullopt;
}

// The layer with its graph expanded (none: it cannot be).
std::optional<ScatterLayer> expanded(const ScatterLayer& l, std::span<const ScatterSubgraph> graphs) {
    ScatterLayer out = l;
    if (l.graph && has_subgraph_nodes(*l.graph) && expand_scatter_graph(*l.graph, graphs, *out.graph)) return std::nullopt;
    return out;
}
bool runs_subgraphs(const ScatterLayer& l) { return !l.dense && l.graph && has_subgraph_nodes(*l.graph); }

} // namespace

std::optional<std::string> check_scatter_layers(std::span<const ScatterLayer> layers, std::span<const ScatterSubgraph> graphs) {
    if (std::none_of(layers.begin(), layers.end(), runs_subgraphs)) return check_layers_together(layers);
    // Their graphs as placed: the avoid_layer nodes of the subgraphs they run are theirs too.
    std::vector<ScatterLayer> flat;
    flat.reserve(layers.size());
    for (const ScatterLayer& l : layers) {
        std::optional<ScatterLayer> e = expanded(l, graphs);
        if (!e) {
            ScatterGraph unused;
            return "layer \"" + l.name + "\": its graph: " + expand_scatter_graph(*l.graph, graphs, unused).value_or("");
        }
        flat.push_back(std::move(*e));
    }
    return check_layers_together(flat);
}

namespace {
ScatterLayer blank_dense(const ScatterLayer& l) {
    ScatterLayer b;
    b.name = l.name;
    b.dense = true;
    return b;
}
} // namespace

std::vector<ScatterLayer> placed_layers(std::span<const ScatterLayer> layers, std::span<const ScatterSubgraph> graphs) {
    std::vector<ScatterLayer> out;
    out.reserve(layers.size());
    for (const ScatterLayer& l : layers) {
        if (l.dense) {
            out.push_back(blank_dense(l));
        } else if (runs_subgraphs(l)) {
            std::optional<ScatterLayer> e = expanded(l, graphs);
            if (!e) {
                e = l;
                e->graph = ScatterGraph{}; // (checks refuse such a layer: if one is here, it places nothing)
            }
            out.push_back(std::move(*e));
        } else {
            out.push_back(l);
        }
    }
    return out;
}

namespace {

// A layer's brush dabs, each list apart (its erase first, then each paint node's), and the layer
// without them.
std::vector<std::vector<ScatterDab>> dab_lists(const ScatterLayer& l) {
    std::vector<std::vector<ScatterDab>> out{l.erase};
    if (l.graph) {
        for (const ScatterNode& n : l.graph->nodes) out.push_back(n.dabs);
    }
    return out;
}
ScatterLayer without_dabs(ScatterLayer l) {
    l.erase.clear();
    if (l.graph) {
        for (ScatterNode& n : l.graph->nodes) n.dabs.clear();
    }
    return l;
}
bool dab_before(const ScatterDab& a, const ScatterDab& b) {
    return std::tie(a.x, a.z, a.radius) < std::tie(b.x, b.z, b.radius);
}
// Whether two layers place alike: equal but for where the editor draws their graphs' nodes.
bool same_but_graph(const ScatterLayer& a, const ScatterLayer& b);
bool same_placing(const ScatterLayer& a, const ScatterLayer& b) {
    if (!same_but_graph(a, b) || a.graph.has_value() != b.graph.has_value()) return false;
    return !a.graph || same_placed_graph(*a.graph, *b.graph);
}
constexpr usize k_max_brushed_cells = 64; // more: one box round them all
bool cell_before(CellCoord a, CellCoord b) { return a.z != b.z ? a.z < b.z : a.x < b.x; }

} // namespace

std::optional<std::vector<ScatterArea>> brushed_areas(std::span<const ScatterLayer> layers,
                                                      std::span<const ScatterSubgraph> graphs,
                                                      std::span<const ScatterLayer> placed) {
    if (layers.size() != placed.size()) return std::nullopt;
    // Compared with their graphs expanded as placed: a library graph changed changes more than dabs.
    // (Brushes paint only layers' own graphs, so the dabs are where they were.)
    std::vector<ScatterLayer> flat;
    if (std::any_of(layers.begin(), layers.end(), runs_subgraphs)) {
        flat = placed_layers(layers, graphs);
        layers = flat;
    }
    // The 64 m cells the changed dabs touch (a stroke's hundreds of dabs: a few cells).
    std::vector<CellCoord> cells;
    bool too_many = false;
    ScatterArea all{1e300, 1e300, -1e300, -1e300};
    for (usize i = 0; i < layers.size(); ++i) {
        const ScatterLayer& l = layers[i];
        if (l.dense) {
            if (!(placed[i].dense && placed[i].name == l.name)) return std::nullopt;
            continue;
        }
        if (same_placing(l, placed[i])) continue;
        if (!same_placing(without_dabs(l), without_dabs(placed[i]))) return std::nullopt;
        // The dabs in one list and not the same list of the other (painted, erased, or taken back;
        // a dab moved from one list to another counts in both).
        std::vector<std::vector<ScatterDab>> now = dab_lists(l), was = dab_lists(placed[i]);
        for (usize k = 0; k < now.size(); ++k) {
            std::vector<ScatterDab>& a = now[k];
            std::vector<ScatterDab>& b = was[k];
            if (a == b) continue;
            std::vector<ScatterDab> changed;
            // (A stroke adds to the end, and its undo takes the end off: the tail alone, no sorting of
            // tens of thousands of dabs every frame of a drag.)
            const std::vector<ScatterDab>& longer = a.size() >= b.size() ? a : b;
            const std::vector<ScatterDab>& shorter = a.size() >= b.size() ? b : a;
            if (std::equal(shorter.begin(), shorter.end(), longer.begin())) {
                changed.assign(longer.begin() + static_cast<std::ptrdiff_t>(shorter.size()), longer.end());
            } else {
                std::sort(a.begin(), a.end(), dab_before);
                std::sort(b.begin(), b.end(), dab_before);
                std::set_symmetric_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(changed), dab_before);
            }
            for (const ScatterDab& d : changed) {
                const double r = d.radius;
                all = {std::min(all.from_x, d.x - r), std::min(all.from_z, d.z - r), std::max(all.to_x, d.x + r),
                       std::max(all.to_z, d.z + r)};
                if (too_many) continue;
                const CellCoord lo = cell_of({d.x - r, 0.0, d.z - r}), hi = cell_of({d.x + r, 0.0, d.z + r});
                for (i64 z = lo.z; z <= hi.z; ++z) {
                    for (i64 x = lo.x; x <= hi.x; ++x) cells.push_back({static_cast<i32>(x), static_cast<i32>(z)});
                }
                if (cells.size() > k_max_brushed_cells * 16) { // (dedupe now and then: a stroke's dabs share cells)
                    std::sort(cells.begin(), cells.end(), cell_before);
                    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
                    too_many = cells.size() > k_max_brushed_cells;
                }
            }
        }
    }
    std::sort(cells.begin(), cells.end(), cell_before);
    cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
    std::vector<ScatterArea> out;
    if (too_many || cells.size() > k_max_brushed_cells) {
        out.push_back(all);
        return out;
    }
    for (const CellCoord c : cells) {
        out.push_back({c.x * k_cell_size, c.z * k_cell_size, (c.x + 1) * k_cell_size, (c.z + 1) * k_cell_size});
    }
    return out;
}

namespace {

// Whether two layers are alike but for their graphs. Every field is bound, so a field added to
// ScatterLayer stops this compiling until it is compared here too.
bool same_but_graph(const ScatterLayer& a, const ScatterLayer& b) {
    [[maybe_unused]] const auto& [a_name, a_items, a_spacing, a_density, a_jitter, a_clump_size, a_clumping, a_height_min,
                                  a_height_max, a_slope_min, a_slope_max, a_area, a_outline, a_avoid, a_erase, a_graph,
                                  a_dense, a_reach, a_draw, a_keep_dry, a_keep_bare, a_seed,
                                  a_visible] = a;
    [[maybe_unused]] const auto& [b_name, b_items, b_spacing, b_density, b_jitter, b_clump_size, b_clumping, b_height_min,
                                  b_height_max, b_slope_min, b_slope_max, b_area, b_outline, b_avoid, b_erase, b_graph,
                                  b_dense, b_reach, b_draw, b_keep_dry, b_keep_bare, b_seed,
                                  b_visible] = b;
    if (!same_but_grime(a_items, b_items)) return false;
    return std::tie(a_name, a_spacing, a_density, a_jitter, a_clump_size, a_clumping, a_height_min, a_height_max,
                    a_slope_min, a_slope_max, a_area, a_outline, a_avoid, a_erase, a_dense, a_reach, a_draw, a_keep_dry, a_keep_bare,
                    a_seed, a_visible) ==
           std::tie(b_name, b_spacing, b_density, b_jitter, b_clump_size, b_clumping, b_height_min, b_height_max,
                    b_slope_min, b_slope_max, b_area, b_outline, b_avoid, b_erase, b_dense, b_reach, b_draw, b_keep_dry, b_keep_bare,
                    b_seed, b_visible);
}

} // namespace

bool same_but_grime(const std::vector<ScatterItem>& a, const std::vector<ScatterItem>& b) {
    if (a.size() != b.size()) return false;
    for (usize k = 0; k < a.size(); ++k) {
        if (a[k].material.grime == b[k].material.grime) {
            if (!(a[k] == b[k])) return false;
            continue;
        }
        ScatterItem alike = b[k]; // (copied only while they differ: until what was placed takes the new grime)
        alike.material.grime = a[k].material.grime;
        if (!(a[k] == alike)) return false;
    }
    return true;
}

bool same_scatter_grime(std::span<const ScatterLayer> layers, std::span<const ScatterLayer> placed) {
    for (usize i = 0; i < std::min(layers.size(), placed.size()); ++i) {
        if (layers[i].dense) continue;
        const std::vector<ScatterItem>&a = layers[i].items, &b = placed[i].items;
        for (usize k = 0; k < std::min(a.size(), b.size()); ++k) {
            if (a[k].material.grime != b[k].material.grime) return false;
        }
    }
    return true;
}

bool same_placed_layers(std::span<const ScatterLayer> layers, std::span<const ScatterSubgraph> graphs,
                        std::span<const ScatterLayer> placed) {
    if (layers.size() != placed.size()) return false;
    for (usize i = 0; i < layers.size(); ++i) {
        const ScatterLayer& l = layers[i];
        const ScatterLayer& p = placed[i];
        if (l.dense) {
            if (!(p.dense && p.name == l.name)) return false;
        } else if (runs_subgraphs(l)) {
            if (!p.graph || !same_but_graph(l, p) || !expands_to(*l.graph, graphs, *p.graph)) return false;
        } else if (!same_placing(l, p)) { // (a node moved in the editor places nothing again)
            return false;
        }
    }
    return true;
}

} // namespace giant::world
