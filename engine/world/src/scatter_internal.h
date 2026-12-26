// What scatter.cpp and scatter_graph.cpp share: the hashes and noise every
// placement is drawn from, and a placement before it is a transform.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/world/scatter.h"
#include "giant/world/scatter_graph.h"
#include "giant/world/scene.h"
#include "giant/world/terrain.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <memory>
#include <vector>

namespace giant::world::scatter_detail {

inline constexpr double k_pi = 3.14159265358979323846;

inline u64 mix(u64 x) { // splitmix64's finaliser
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

// A hash of a grid point: the same for the same seed, point and use.
inline u64 point_hash(u32 seed, i64 gx, i64 gz, u64 use) {
    return mix(mix(mix(u64{seed} ^ (use << 32)) ^ static_cast<u64>(gx)) ^ static_cast<u64>(gz));
}

// [0, 1) from a hash's top 53 bits.
inline double unit(u64 h) { return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0); }

inline double smoothstep(double a, double b, double v) {
    const double t = std::clamp((v - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Smooth value noise in [0, 1), `size` metres between its lattice points.
inline double clump_noise(u32 seed, double x, double z, double size) {
    const double fx = x / size, fz = z / size;
    const double x0 = std::floor(fx), z0 = std::floor(fz);
    const auto gx = static_cast<i64>(x0), gz = static_cast<i64>(z0);
    const double tx = smoothstep(0.0, 1.0, fx - x0), tz = smoothstep(0.0, 1.0, fz - z0);
    const auto at = [&](i64 i, i64 j) { return unit(point_hash(seed, gx + i, gz + j, 7)); };
    const double a = at(0, 0) + (at(1, 0) - at(0, 0)) * tx;
    const double b = at(0, 1) + (at(1, 1) - at(0, 1)) * tx;
    return a + (b - a) * tz;
}

// Whether (x, z) is inside a polygon (even-odd; on an edge counts as either).
inline bool inside_outline(const std::vector<GroundPoint>& outline, double x, double z) {
    bool in = false;
    for (usize a = 0, b = outline.size() - 1; a < outline.size(); b = a++) {
        const GroundPoint& p = outline[a];
        const GroundPoint& q = outline[b];
        if ((p.z > z) != (q.z > z) && x < (q.x - p.x) * (z - p.z) / (q.z - p.z) + p.x) in = !in;
    }
    return in;
}

// A rectangle on the ground (x, z metres; corners included).
struct Box {
    double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
    Box grown(double d) const { return {x0 - d, z0 - d, x1 + d, z1 + d}; }
    bool holds(double x, double z) const { return x >= x0 && x <= x1 && z >= z0 && z <= z1; }
};

// The dabs of a brush that reach a box (a cell and its reach), to tell points inside any of them:
// binned in squares about two of their mean radius wide, so a point looks at the few dabs of its
// square (thousands of dabs over a cell cost a placement no more than a few).
struct DabsNear {
    std::vector<ScatterDab> dabs;
    Box bounds{0.0, 0.0, -1.0, -1.0}; // all of them (empty: none)
    double bin = 1.0;
    i64 side_x = 0, side_z = 0;
    std::vector<u32> first; // per square: where its dabs start in `in` (one more at the end)
    std::vector<u32> in;    // dabs' indices, square by square
    DabsNear(const std::vector<ScatterDab>& all, const Box& box) {
        double sum = 0.0;
        for (const ScatterDab& d : all) {
            const double r = d.radius;
            if (!(d.x + r >= box.x0 && d.x - r <= box.x1 && d.z + r >= box.z0 && d.z - r <= box.z1)) continue;
            if (dabs.empty()) bounds = {d.x - r, d.z - r, d.x + r, d.z + r};
            bounds = {std::min(bounds.x0, d.x - r), std::min(bounds.z0, d.z - r), std::max(bounds.x1, d.x + r),
                      std::max(bounds.z1, d.z + r)};
            dabs.push_back(d);
            sum += r;
        }
        if (dabs.size() <= 8) return; // (a few: looked at one by one)
        constexpr i64 k_most = 128;   // squares a side at most
        const double w = bounds.x1 - bounds.x0, h = bounds.z1 - bounds.z0;
        bin = std::max({2.0 * sum / static_cast<double>(dabs.size()), w / k_most, h / k_most, 1e-3});
        side_x = std::min<i64>(k_most, static_cast<i64>(w / bin) + 1);
        side_z = std::min<i64>(k_most, static_cast<i64>(h / bin) + 1);
        const auto squares = [&](const ScatterDab& d, auto&& each) {
            const i64 x0 = square(d.x - d.radius, bounds.x0, side_x), x1 = square(d.x + d.radius, bounds.x0, side_x);
            const i64 z0 = square(d.z - d.radius, bounds.z0, side_z), z1 = square(d.z + d.radius, bounds.z0, side_z);
            for (i64 z = z0; z <= z1; ++z) {
                for (i64 x = x0; x <= x1; ++x) each(static_cast<usize>(z * side_x + x));
            }
        };
        first.assign(static_cast<usize>(side_x * side_z) + 1, 0);
        for (const ScatterDab& d : dabs) squares(d, [&](usize k) { ++first[k + 1]; });
        for (usize k = 1; k < first.size(); ++k) first[k] += first[k - 1];
        in.resize(first.back());
        std::vector<u32> at(first.begin(), first.end() - 1);
        for (u32 i = 0; i < dabs.size(); ++i) squares(dabs[i], [&](usize k) { in[at[k]++] = i; });
    }
    i64 square(double v, double from, i64 side) const {
        return std::clamp<i64>(static_cast<i64>(std::floor((v - from) / bin)), 0, side - 1);
    }
    bool empty() const { return dabs.empty(); }
    // Whether any dab holding (x, z) meets `test` (each dab holding it is in its square).
    template <typename Test> bool any_holding(double x, double z, Test&& test) const {
        if (!bounds.holds(x, z)) return false;
        if (first.empty()) return std::any_of(dabs.begin(), dabs.end(), test);
        const usize k = static_cast<usize>(square(z, bounds.z0, side_z) * side_x + square(x, bounds.x0, side_x));
        for (u32 j = first[k]; j < first[k + 1]; ++j) {
            if (test(dabs[in[j]])) return true;
        }
        return false;
    }
    bool holds(double x, double z) const {
        if (!bounds.holds(x, z)) return false;
        const auto inside = [&](const ScatterDab& d) {
            const double dx = x - d.x, dz = z - d.z, r = d.radius;
            return dx * dx + dz * dz <= r * r;
        };
        if (first.empty()) return std::any_of(dabs.begin(), dabs.end(), inside);
        const usize k = static_cast<usize>(square(z, bounds.z0, side_z) * side_x + square(x, bounds.x0, side_x));
        for (u32 j = first[k]; j < first[k + 1]; ++j) {
            if (inside(dabs[in[j]])) return true;
        }
        return false;
    }
};

// A placement before it is a transform: where it stands, its item, its
// scale (all told), turn about up (radians), lean (0 upright to 1 along
// the ground) and how far it sinks at scale 1 (metres).
struct Placement {
    double x = 0.0, z = 0.0, ground = 0.0;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    u32 item = 0;
    float scale = 1.0f;
    float yaw = 0.0f;
    float align = 0.0f;
    float sink = 0.0f;
    bool baked = false; // frozen by hand (bake_path): stands, whatever keeps off the path now
};

// Where a place on the ground is: x and z.
struct GroundXZ {
    double x = 0.0, z = 0.0;
};

// The ground near a box that trails and roads keep clear, as a layer that keeps off them sees it
// (nothing for any other, or with no path near). In scatter_graph.cpp.
class PathClearing {
public:
    PathClearing(const ScatterLayer& layer, const ScatterFeatures* features, const Box& box);
    ~PathClearing();
    PathClearing(const PathClearing&) = delete;
    PathClearing& operator=(const PathClearing&) = delete;
    bool holds(double x, double z) const;

private:
    struct Lines;
    std::unique_ptr<Lines> m_lines;
};

// Appends where every point of `layers[index]` standing in `box` is (its own
// rules or graph; hidden or not). For a layer avoided by others, which
// avoids nothing itself: its placements. In scatter.cpp.
void layer_points_in(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, const Box& box,
                     std::vector<GroundXZ>& out, const ScatterFeatures* features);

// Appends the placements of `layers[index]`'s graph standing in `box`, in a
// fixed order; with `stats`, what each node did. With `graph`, that graph
// stands in for the layer's; with `points`, the output's points standing in
// `box` go there instead of placements (scatter_node_points). In
// scatter_graph.cpp.
void graph_placements(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, const Box& box,
                      std::vector<Placement>& out, const ScatterFeatures* features,
                      std::vector<ScatterNodeStats>* stats = nullptr, const ScatterGraph* graph = nullptr,
                      std::vector<ScatterNodePoint>* points = nullptr);

} // namespace giant::world::scatter_detail
