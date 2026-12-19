// The pieces make_tree grows trees from (tree.cpp), shared with make_assembly_tree
// (assembly.cpp): within the geometry module only.
#pragma once

#include "giant/core/math.h"
#include "giant/geometry/tree.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace giant::geometry::detail {

// splitmix64: the same numbers everywhere.
class Random {
public:
    explicit Random(u64 seed) : m_state(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {}
    u64 bits() {
        u64 z = (m_state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    float unit() { return static_cast<float>(bits() >> 40) * (1.0f / 16777216.0f); } // [0, 1)
    float range(float lo, float hi) { return lo + (hi - lo) * unit(); }
    u32 count(u32 lo, u32 hi) { return lo + static_cast<u32>(bits() % (static_cast<u64>(hi - lo) + 1)); }

private:
    u64 m_state;
};

inline const Vec3 k_up{0.0f, 1.0f, 0.0f};

// Any unit vector perpendicular to the unit `v`.
inline Vec3 perpendicular(const Vec3& v) {
    const Vec3 other = std::fabs(v.y) < 0.9f ? k_up : Vec3{1.0f, 0.0f, 0.0f};
    return normalize_or_zero(cross(v, other));
}

// `v` turned by `radians` round the unit `axis`.
inline Vec3 turn(const Vec3& v, const Vec3& axis, float radians) { return rotate(quat_from_axis_angle(axis, radians), v); }

// A grown branch: its centre line and radius there, foot first.
struct Limb {
    std::vector<Vec3> points;
    std::vector<float> radii;
    float length = 0.0f;
    u32 level = 0;

    // The point and radius a fraction `t` (0 to 1) along it, and the direction there.
    void at(float t, Vec3& point, float& radius, Vec3& direction) const {
        const float f = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(points.size() - 1);
        const usize i = std::min(static_cast<usize>(f), points.size() - 2);
        const float u = f - static_cast<float>(i);
        point = lerp(points[i], points[i + 1], u);
        radius = radii[i] + (radii[i + 1] - radii[i]) * u;
        direction = normalize_or_zero(points[i + 1] - points[i]);
    }
};

struct Growth {
    float up = 0.0f;     // pull towards +Y a metre (negative: droop)
    float wobble = 0.0f; // random turn a metre, radians
};


struct LeafShape {
    float length = 0.2f;
    float width = 0.1f;
    bool needle = false; // two triangles (a narrow blade), else four round a raised midrib
    bool comb = false;   // set to both sides of the twig, flat (a fir's frond), else round it
};

// Grows a branch from `start` along `direction`, `length` long, its radius
// tapering from r0 to r1, in steps of about `step` metres.
Limb grow(Random& random, const Vec3& start, Vec3 direction, float length, float r0, float r1, float step,
          const Growth& growth, u32 level);
// A tube round a limb: rings of vertices carried along without twisting.
void add_tube(const Limb& limb, TriangleMesh& mesh);
// One leaf from `base` along `along`, its face towards `facing` (both unit, perpendicular).
void add_leaf(TriangleMesh& mesh, const Vec3& base, const Vec3& along, const Vec3& facing, const LeafShape& shape);
// Leaves along the outer `from` to 1 of each limb, `per_node` round each node, nodes spaced so
// about `target` leaves are placed in all (into out.leaves, counted in out.leaf_count).
void add_leaves(Random& random, const std::vector<const Limb*>& carriers, float from, u32 per_node, u32 target,
                const LeafShape& shape, float lift, TreeMeshes& out);

} // namespace giant::geometry::detail
