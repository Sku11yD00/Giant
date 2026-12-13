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
};

// Where a place on the ground is: x and z.
struct GroundXZ {
    double x = 0.0, z = 0.0;
};

// Appends where every point of `layers[index]` standing in `box` is (its own
// rules or graph; hidden or not). For a layer avoided by others, which
// avoids nothing itself: its placements. In scatter.cpp.
void layer_points_in(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, const Box& box,
                     std::vector<GroundXZ>& out, const ScatterFeatures* features);

// Appends the placements of `layers[index]`'s graph standing in `box`, in a
// fixed order; with `stats`, what each node did. In scatter_graph.cpp.
void graph_placements(std::span<const ScatterLayer> layers, usize index, const Terrain& terrain, const Box& box,
                      std::vector<Placement>& out, const ScatterFeatures* features,
                      std::vector<ScatterNodeStats>* stats = nullptr);

} // namespace giant::world::scatter_detail
