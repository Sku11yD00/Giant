#include "giant/geometry/tree.h"

#include "giant/core/assert.h"
#include "giant/core/math.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace giant::geometry {

const char* to_string(TreeKind kind) {
    switch (kind) {
    case TreeKind::broadleaf: return "broadleaf";
    case TreeKind::conifer: return "conifer";
    }
    return "broadleaf";
}

std::optional<TreeKind> tree_kind_from_string(std::string_view name) {
    if (name == "broadleaf") return TreeKind::broadleaf;
    if (name == "conifer") return TreeKind::conifer;
    return std::nullopt;
}

namespace {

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

const Vec3 k_up{0.0f, 1.0f, 0.0f};

// Any unit vector perpendicular to the unit `v`.
Vec3 perpendicular(const Vec3& v) {
    const Vec3 other = std::fabs(v.y) < 0.9f ? k_up : Vec3{1.0f, 0.0f, 0.0f};
    return normalize_or_zero(cross(v, other));
}

// `v` turned by `radians` round the unit `axis`.
Vec3 turn(const Vec3& v, const Vec3& axis, float radians) { return rotate(quat_from_axis_angle(axis, radians), v); }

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

// Grows a branch from `start` along `direction`, `length` long, its radius
// tapering from r0 to r1, in steps of about `step` metres.
Limb grow(Random& random, const Vec3& start, Vec3 direction, float length, float r0, float r1, float step,
          const Growth& growth, u32 level) {
    Limb limb;
    limb.level = level;
    limb.length = length;
    const u32 steps = std::max(2u, static_cast<u32>(std::ceil(length / step)));
    const float ds = length / static_cast<float>(steps);
    Vec3 at = start;
    direction = normalize_or_zero(direction);
    limb.points.push_back(at);
    limb.radii.push_back(r0);
    for (u32 i = 1; i <= steps; ++i) {
        const Vec3 side = perpendicular(direction);
        const Vec3 wobbled = turn(side, direction, random.range(0.0f, 2.0f * k_pi));
        direction = normalize_or_zero(direction + k_up * (growth.up * ds) + wobbled * (growth.wobble * ds));
        if (direction.y < -0.95f) direction = normalize_or_zero(direction + k_up * 0.5f);
        at = at + direction * ds;
        const float t = static_cast<float>(i) / static_cast<float>(steps);
        limb.points.push_back(at);
        limb.radii.push_back(r0 + (r1 - r0) * t);
    }
    return limb;
}

// A tube round each limb: rings of vertices carried along without twisting.
void add_tube(const Limb& limb, TriangleMesh& mesh) {
    const usize n = limb.points.size();
    const float r0 = limb.radii.front();
    const u32 sides = std::clamp(static_cast<u32>(std::lround(2.0f * k_pi * r0 / 0.05f)), 3u, 16u);
    Vec3 tangent = normalize_or_zero(limb.points[1] - limb.points[0]);
    Vec3 normal = perpendicular(tangent);
    float along = 0.0f;
    const float around = std::max(2.0f * k_pi * r0, 0.05f); // metres round its foot (one image a metre)
    const u32 first = static_cast<u32>(mesh.vertices.size());
    for (usize i = 0; i < n; ++i) {
        Vec3 next = i + 1 < n ? normalize_or_zero(limb.points[i + 1] - limb.points[i]) : tangent;
        if (i > 0) along += length(limb.points[i] - limb.points[i - 1]);
        const Vec3 direction = normalize_or_zero(tangent + next);
        // Parallel transport: the ring's frame turned from the last direction to this one.
        normal = normalize_or_zero(normal - direction * dot(normal, direction));
        if (length_squared(normal) < 0.5f) normal = perpendicular(direction);
        const Vec3 binormal = cross(direction, normal);
        for (u32 s = 0; s <= sides; ++s) {
            const float a = 2.0f * k_pi * static_cast<float>(s % sides) / static_cast<float>(sides);
            const Vec3 radial = normal * std::cos(a) + binormal * std::sin(a);
            Vertex v;
            v.position = limb.points[i] + radial * limb.radii[i];
            v.normal = radial;
            v.uv = {around * static_cast<float>(s) / static_cast<float>(sides), -along};
            mesh.vertices.push_back(v);
        }
        tangent = next;
    }
    const u32 ring = sides + 1;
    for (u32 i = 0; i + 1 < static_cast<u32>(n); ++i) {
        for (u32 s = 0; s < sides; ++s) {
            const u32 a = first + i * ring + s;
            const u32 b = a + 1;
            const u32 c = a + ring;
            const u32 d = c + 1;
            // Counter-clockwise seen from outside: round the ring is +binormal-ish, along is +direction.
            for (const u32 k : {a, b, d, a, d, c}) mesh.indices.push_back(k);
        }
    }
    // The tip closed with a point (a twig's end, a leader's top).
    const Vec3 tip_direction = normalize_or_zero(limb.points[n - 1] - limb.points[n - 2]);
    Vertex tip;
    tip.position = limb.points[n - 1] + tip_direction * limb.radii[n - 1];
    tip.normal = tip_direction;
    tip.uv = {0.0f, -along};
    const u32 t = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(tip);
    const u32 last = first + static_cast<u32>(n - 1) * ring;
    for (u32 s = 0; s < sides; ++s) {
        for (const u32 k : {last + s, last + s + 1, t}) mesh.indices.push_back(k);
    }
}

// Pushes a triangle so it faces `facing` (counter-clockwise seen from that side).
void add_facing(TriangleMesh& mesh, u32 a, u32 b, u32 c, const Vec3& facing) {
    const Vec3& pa = mesh.vertices[a].position;
    const Vec3 n = cross(mesh.vertices[b].position - pa, mesh.vertices[c].position - pa);
    if (dot(n, facing) < 0.0f) std::swap(b, c);
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
}

struct LeafShape {
    float length = 0.2f;
    float width = 0.1f;
    bool needle = false; // two triangles (a narrow blade), else four round a raised midrib
    bool comb = false;   // set to both sides of the twig, flat (a fir's frond), else round it
};

// One leaf from `base` along `along`, its face towards `facing` (both unit, perpendicular).
void add_leaf(TriangleMesh& mesh, const Vec3& base, const Vec3& along, const Vec3& facing, const LeafShape& shape) {
    const Vec3 side = cross(facing, along); // +u across the leaf
    const u32 first = static_cast<u32>(mesh.vertices.size());
    const auto put = [&](const Vec3& p, const Vec3& n, float u, float v) {
        Vertex vertex;
        vertex.position = p;
        vertex.normal = normalize_or_zero(n);
        vertex.uv = {u, v};
        mesh.vertices.push_back(vertex);
    };
    const float l = shape.length;
    const float w = shape.width * 0.5f;
    put(base, facing, 0.5f, 1.0f);                                                  // 0 base
    put(base + along * (0.4f * l) - side * w, facing - side * 0.35f, 0.0f, 0.6f);   // 1 left
    put(base + along * l, facing, 0.5f, 0.0f);                                      // 2 tip
    put(base + along * (0.4f * l) + side * w, facing + side * 0.35f, 1.0f, 0.6f);   // 3 right
    if (shape.needle) {
        add_facing(mesh, first, first + 1, first + 2, facing);
        add_facing(mesh, first, first + 2, first + 3, facing);
        return;
    }
    put(base + along * (0.45f * l) + facing * (0.12f * w), facing, 0.5f, 0.55f);    // 4 midrib, raised
    add_facing(mesh, first, first + 1, first + 4, facing);
    add_facing(mesh, first + 1, first + 2, first + 4, facing);
    add_facing(mesh, first + 2, first + 3, first + 4, facing);
    add_facing(mesh, first + 3, first, first + 4, facing);
}

// Leaves along the outer `from` to 1 of each limb, `per_node` round each node, nodes spaced so
// about `target` leaves are placed in all.
void add_leaves(Random& random, const std::vector<const Limb*>& carriers, float from, u32 per_node, u32 target,
                const LeafShape& shape, float lift, TreeMeshes& out) {
    float total = 0.0f;
    for (const Limb* limb : carriers) total += limb->length * (1.0f - from);
    if (!(total > 0.0f)) return;
    const float spacing = total * static_cast<float>(per_node) / static_cast<float>(std::max(target, 1u));
    float phase = 0.0f;
    for (const Limb* limb : carriers) {
        const float span = limb->length * (1.0f - from);
        const u32 nodes = std::max(1u, static_cast<u32>(span / spacing));
        for (u32 k = 0; k < nodes; ++k) {
            const float t = from + (1.0f - from) * (static_cast<float>(k) + random.range(0.2f, 0.8f)) / static_cast<float>(nodes);
            Vec3 at;
            float radius = 0.0f;
            Vec3 direction;
            limb->at(t, at, radius, direction);
            Vec3 side = perpendicular(direction);
            if (shape.comb) {
                const Vec3 level = normalize_or_zero(cross(direction, k_up));
                if (length_squared(level) > 0.5f) side = level;
            }
            phase += 2.399963f; // the golden angle
            for (u32 j = 0; j < per_node; ++j) {
                const float spin = (shape.comb ? random.range(-0.9f, 0.9f) : phase) +
                                   2.0f * k_pi * static_cast<float>(j) / static_cast<float>(per_node);
                const Vec3 out_dir = turn(side, direction, spin);
                // Out from the twig, forward, and up towards the light.
                Vec3 along = normalize_or_zero(direction * random.range(0.4f, 0.9f) + out_dir + k_up * lift);
                if (length_squared(along) < 0.5f) along = out_dir;
                Vec3 facing = normalize_or_zero(k_up - along * dot(k_up, along));
                if (length_squared(facing) < 0.5f) facing = perpendicular(along);
                facing = turn(facing, along, random.range(-0.6f, 0.6f)); // rolled about its midrib
                LeafShape s = shape;
                const float size = random.range(0.8f, 1.2f);
                s.length *= size;
                s.width *= size;
                add_leaf(out.leaves, at + out_dir * radius, along, facing, s);
                ++out.leaf_count;
            }
        }
    }
}

void make_broadleaf(Random& random, TreeMeshes& out) {
    const float height = 12.0f * random.range(0.85f, 1.15f);
    std::vector<Limb> limbs;
    limbs.reserve(4096);
    // (One draw a statement: two in one expression are drawn in an order each compiler chooses.)
    const float lean_towards = random.range(0.0f, 2.0f * k_pi);
    const float lean_by = random.range(0.0f, 0.08f);
    const Vec3 lean = normalize_or_zero(k_up + turn({1.0f, 0.0f, 0.0f}, k_up, lean_towards) * lean_by);
    const float trunk_r = 0.022f * height;
    limbs.push_back(grow(random, {0.0f, -0.3f, 0.0f}, lean, 0.85f * height, trunk_r, 0.12f * trunk_r, 0.5f, {0.02f, 0.03f}, 0));
    const usize trunk = 0;
    // Limbs up the trunk in a spiral, the lower ones longer, curving up.
    const u32 limb_count = random.count(10, 13);
    float spin = random.range(0.0f, 2.0f * k_pi);
    for (u32 i = 0; i < limb_count; ++i) {
        const float t = 0.32f + 0.58f * (static_cast<float>(i) + random.range(0.0f, 0.8f)) / static_cast<float>(limb_count);
        Vec3 at;
        float r = 0.0f;
        Vec3 d;
        limbs[trunk].at(t, at, r, d);
        spin += 2.399963f + random.range(-0.3f, 0.3f);
        const Vec3 out_dir = turn(perpendicular(d), d, spin);
        const float rise = degrees_to_radians(random.range(30.0f, 55.0f));
        const Vec3 dir = normalize_or_zero(d * std::cos(rise) + out_dir * std::sin(rise) * 1.4f);
        const float len = height * (0.5f - 0.28f * (t - 0.32f) / 0.58f) * random.range(0.85f, 1.15f);
        limbs.push_back(grow(random, at, dir, len, 0.6f * r, 0.08f * r, 0.4f, {0.12f, 0.12f}, 1));
    }
    // Branches off the limbs (and the leader's top), then twigs off those.
    const auto split = [&](u32 level, u32 lo, u32 hi, float from, float share, float angle_lo, float angle_hi, float up) {
        const usize end = limbs.size();
        for (usize p = 0; p < end; ++p) {
            if (limbs[p].level != level - 1 && !(level == 2 && p == trunk)) continue;
            const u32 count = random.count(lo, hi);
            for (u32 i = 0; i < count; ++i) {
                const float t = from + (1.0f - from) * (static_cast<float>(i) + random.range(0.1f, 0.9f)) / static_cast<float>(count);
                if (p == trunk && t < 0.8f) continue; // the leader branches only near its top
                Vec3 at;
                float r = 0.0f;
                Vec3 d;
                limbs[p].at(t, at, r, d);
                const Vec3 out_dir = turn(perpendicular(d), d, random.range(0.0f, 2.0f * k_pi));
                const float a = degrees_to_radians(random.range(angle_lo, angle_hi));
                const Vec3 dir = normalize_or_zero(d * std::cos(a) + out_dir * std::sin(a));
                const float len = limbs[p].length * share * (1.0f - 0.45f * t) * random.range(0.8f, 1.2f);
                const float r0 = std::max(0.6f * r, 0.004f);
                limbs.push_back(grow(random, at, dir, len, r0, std::max(0.15f * r0, 0.003f), std::max(0.15f, len / 6.0f),
                                     {up, 0.25f}, level));
            }
        }
    };
    split(2, 5, 7, 0.25f, 0.5f, 35.0f, 60.0f, 0.15f);
    split(3, 7, 10, 0.2f, 0.45f, 40.0f, 70.0f, 0.2f);
    for (const Limb& limb : limbs) add_tube(limb, out.wood);
    std::vector<const Limb*> twigs;
    for (const Limb& limb : limbs) {
        if (limb.level == 3) twigs.push_back(&limb);
    }
    add_leaves(random, twigs, 0.1f, 3, 45000, {0.16f, 0.09f, false}, 0.6f, out);
}

void make_conifer(Random& random, TreeMeshes& out) {
    const float height = 16.0f * random.range(0.85f, 1.15f);
    std::vector<Limb> limbs;
    limbs.reserve(4096);
    const float trunk_r = 0.018f * height;
    limbs.push_back(grow(random, {0.0f, -0.3f, 0.0f}, k_up, height + 0.3f, trunk_r, 0.01f, 0.5f, {0.05f, 0.01f}, 0));
    const float crown_base = 0.25f * height; // (a forest's conifer: the low limbs shed, room to walk under)
    // Whorls of branches up the trunk, longest at the bottom (a cone), drooping low down.
    float h = crown_base;
    float spin = random.range(0.0f, 2.0f * k_pi);
    while (h < 0.97f * height) {
        const float u = (h - crown_base) / (height - crown_base);
        const float reach = 0.27f * height * std::pow(1.0f - u, 0.9f) + 0.15f;
        const u32 count = random.count(5, 6);
        spin += random.range(0.4f, 0.9f);
        Vec3 at;
        float r = 0.0f;
        Vec3 d;
        limbs[0].at((h + 0.3f) / (height + 0.3f), at, r, d);
        for (u32 i = 0; i < count; ++i) {
            const Vec3 out_dir = turn({1.0f, 0.0f, 0.0f}, k_up, spin + 2.0f * k_pi * (static_cast<float>(i) + random.range(-0.15f, 0.15f)) / static_cast<float>(count));
            const float rise = degrees_to_radians(-8.0f + 33.0f * u + random.range(-5.0f, 5.0f));
            const Vec3 dir = normalize_or_zero(out_dir * std::cos(rise) + k_up * std::sin(rise));
            const float len = reach * random.range(0.85f, 1.1f);
            limbs.push_back(grow(random, at, dir, len, std::clamp(0.14f * r, 0.008f, 0.035f), 0.004f, std::max(0.2f, len / 6.0f),
                                 {-0.08f * (1.0f - u), 0.1f}, 1));
        }
        h += random.range(0.35f, 0.5f);
    }
    // Side shoots off each branch, flat to both sides.
    const usize end = limbs.size();
    for (usize p = 1; p < end; ++p) {
        const u32 count = std::max(2u, static_cast<u32>(limbs[p].length / 0.25f));
        for (u32 i = 0; i < count; ++i) {
            const float t = 0.12f + 0.8f * (static_cast<float>(i) + random.range(0.2f, 0.8f)) / static_cast<float>(count);
            Vec3 at;
            float r = 0.0f;
            Vec3 d;
            limbs[p].at(t, at, r, d);
            Vec3 flat = normalize_or_zero(cross(d, k_up));
            if (length_squared(flat) < 0.5f) flat = perpendicular(d);
            const float side = (i % 2 == 0) ? 1.0f : -1.0f;
            const Vec3 dir = normalize_or_zero(d + flat * (side * random.range(1.0f, 1.6f)));
            const float len = limbs[p].length * 0.32f * (1.0f - 0.6f * t) * random.range(0.8f, 1.2f) + 0.08f;
            limbs.push_back(grow(random, at, dir, len, std::max(0.5f * r, 0.003f), 0.002f, std::max(0.12f, len / 3.0f),
                                 {-0.05f, 0.2f}, 2));
        }
    }
    for (const Limb& limb : limbs) add_tube(limb, out.wood);
    std::vector<const Limb*> carriers;
    for (const Limb& limb : limbs) {
        if (limb.level >= 1) carriers.push_back(&limb);
    }
    // Sprays of needles as short blades to both sides of each shoot, close enough to touch: a frond.
    add_leaves(random, carriers, 0.05f, 2, 100000, {0.09f, 0.035f, true, true}, 0.05f, out);
    out.leaf_triangles = 2;
}

} // namespace

TreeMeshes make_tree(TreeKind kind, u32 seed) {
    Random random((static_cast<u64>(kind) << 32) | seed);
    TreeMeshes out;
    if (kind == TreeKind::conifer) {
        make_conifer(random, out);
    } else {
        make_broadleaf(random, out);
    }
    for (const TriangleMesh* mesh : {&out.wood, &out.leaves}) {
        for (const Vertex& v : mesh->vertices) {
            out.height = std::max(out.height, v.position.y);
            out.crown_radius = std::max(out.crown_radius, std::sqrt(v.position.x * v.position.x + v.position.z * v.position.z));
        }
    }
    generate_tangents(out.wood);
    generate_tangents(out.leaves);
    return out;
}

} // namespace giant::geometry
