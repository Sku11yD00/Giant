#include "giant/geometry/assembly.h"
#include "giant/geometry/chop.h"

#include <array>

#include <map>

#include "giant_test.h"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace giant;
using namespace giant::geometry;

namespace {

// A tapering tube up the y axis from -0.3 to `top`, its middle at (cx, cz).
TriangleMesh tube(float r0, float r1, float top, float cx = 0.0f, float cz = 0.0f, u32 sides = 24, u32 rings = 12) {
    TriangleMesh m;
    for (u32 j = 0; j <= rings; ++j) {
        const float t = static_cast<float>(j) / static_cast<float>(rings);
        const float y = -0.3f + (top + 0.3f) * t;
        const float r = r0 + (r1 - r0) * t;
        for (u32 s = 0; s <= sides; ++s) {
            const float a = 2.0f * k_pi * static_cast<float>(s) / static_cast<float>(sides);
            Vertex v;
            v.normal = {std::sin(a), 0.0f, std::cos(a)};
            v.position = {cx + v.normal.x * r, y, cz + v.normal.z * r};
            v.uv = {static_cast<float>(s) / static_cast<float>(sides), -y};
            m.vertices.push_back(v);
        }
    }
    const u32 ring = sides + 1;
    for (u32 j = 0; j < rings; ++j) {
        for (u32 s = 0; s < sides; ++s) {
            const u32 a = j * ring + s, b = a + 1, c = a + ring, d = c + 1;
            for (const u32 k : {a, b, d, a, d, c}) m.indices.push_back(k);
        }
    }
    return m;
}

float area(const TriangleMesh& m) {
    float sum = 0.0f;
    for (usize t = 0; t + 2 < m.indices.size(); t += 3) {
        const Vec3& a = m.vertices[m.indices[t]].position;
        sum += 0.5f * length(cross(m.vertices[m.indices[t + 1]].position - a, m.vertices[m.indices[t + 2]].position - a));
    }
    return sum;
}

// Every triangle's face is on its vertices' normals' side.
bool faces_out(const TriangleMesh& m) {
    for (usize t = 0; t + 2 < m.indices.size(); t += 3) {
        const Vertex& a = m.vertices[m.indices[t]];
        const Vec3 face = cross(m.vertices[m.indices[t + 1]].position - a.position, m.vertices[m.indices[t + 2]].position - a.position);
        if (length(face) < 1e-9f) continue;
        if (dot(face, a.normal) <= 0.0f) return false;
    }
    return true;
}

void heights(const TriangleMesh& m, float& low, float& high) {
    low = std::numeric_limits<float>::max();
    high = -low;
    for (const Vertex& v : m.vertices) {
        low = std::min(low, v.position.y);
        high = std::max(high, v.position.y);
    }
}

} // namespace

GIANT_TEST("chop: a mesh sliced between two heights ends at them and loses nothing between") {
    const TriangleMesh t = tube(0.3f, 0.2f, 6.0f);
    const float inf = std::numeric_limits<float>::infinity();
    const TriangleMesh below = slice_mesh(t, -inf, 1.1f);
    const TriangleMesh band = slice_mesh(t, 1.1f, 1.45f);
    const TriangleMesh above = slice_mesh(t, 1.45f, inf);
    float lo = 0.0f, hi = 0.0f;
    heights(below, lo, hi);
    GIANT_CHECK(std::fabs(lo + 0.3f) < 1e-5f && std::fabs(hi - 1.1f) < 1e-5f);
    heights(band, lo, hi);
    GIANT_CHECK(std::fabs(lo - 1.1f) < 1e-5f && std::fabs(hi - 1.45f) < 1e-5f);
    heights(above, lo, hi);
    GIANT_CHECK(std::fabs(lo - 1.45f) < 1e-5f && std::fabs(hi - 6.0f) < 1e-5f);
    GIANT_CHECK(std::fabs(area(below) + area(band) + area(above) - area(t)) < 1e-3f * area(t));
    GIANT_CHECK(faces_out(below) && faces_out(band) && faces_out(above));
    // Corners made along a cut are shared: as many new vertices as edges crossed, not two each.
    GIANT_CHECK(below.vertices.size() < below.indices.size());
    GIANT_CHECK(slice_mesh(t, 2.0f, 1.0f).indices.empty());
    GIANT_CHECK(slice_mesh(t, 7.0f, inf).indices.empty());
    GIANT_CHECK(slice_mesh(t, -inf, inf).indices.size() == t.indices.size());
}

GIANT_TEST("chop: a trunk's section is found off the axis and beside a branch passing by") {
    TriangleMesh t = tube(0.3f, 0.2f, 6.0f, 0.1f, -0.05f);
    const TrunkSection plain = trunk_section(t, 1.1f);
    GIANT_CHECK(plain.found);
    const float expect = 0.3f - 0.1f * (1.1f + 0.3f) / 6.3f;
    GIANT_CHECK(std::fabs(plain.radius - expect) < 0.01f);
    GIANT_CHECK(std::fabs(plain.center.x - 0.1f) < 0.005f && std::fabs(plain.center.z + 0.05f) < 0.005f && plain.center.y == 1.1f);
    // A thin tube a metre off crosses the same height: not part of the trunk.
    const TriangleMesh by = tube(0.05f, 0.05f, 6.0f, 1.0f, 0.3f);
    const u32 first = static_cast<u32>(t.vertices.size());
    t.vertices.insert(t.vertices.end(), by.vertices.begin(), by.vertices.end());
    for (const u32 i : by.indices) t.indices.push_back(first + i);
    const TrunkSection with = trunk_section(t, 1.1f);
    GIANT_CHECK(with.found && std::fabs(with.radius - plain.radius) < 1e-3f && std::fabs(with.center.x - plain.center.x) < 1e-3f);
    GIANT_CHECK(!trunk_section(t, 9.0f).found);
    GIANT_CHECK(!trunk_section(TriangleMesh{}, 1.0f).found);
}

GIANT_TEST("chop: a trunk that is not round gives its outline, and a cut face that follows it") {
    // A tube twice as wide along x as along z.
    TriangleMesh t = tube(0.2f, 0.2f, 6.0f, 0.0f, 0.0f);
    for (Vertex& v : t.vertices) v.position.x *= 2.0f;
    const TrunkSection s = trunk_section(t, 1.1f);
    GIANT_CHECK(s.found && std::fabs(s.center.x) < 0.01f && std::fabs(s.center.z) < 0.01f);
    GIANT_CHECK(std::fabs(s.reach(0.0f) - 0.2f) < 0.03f && std::fabs(s.reach(k_pi) - 0.2f) < 0.03f);
    GIANT_CHECK(std::fabs(s.reach(0.5f * k_pi) - 0.4f) < 0.04f && std::fabs(s.reach(1.5f * k_pi) - 0.4f) < 0.04f);
    GIANT_CHECK(std::fabs(s.reach(-0.5f * k_pi) - s.reach(1.5f * k_pi)) < 1e-4f);
    // The face: inside the bark all round, and out to it (a circle of the mean radius reached
    // 0.3 everywhere: past the bark along z, short of it along x).
    const TriangleMesh face = make_cut_face(s, true);
    float widest_x = 0.0f, widest_z = 0.0f;
    for (const Vertex& v : face.vertices) {
        const float in = (v.position.x / 0.4f) * (v.position.x / 0.4f) + (v.position.z / 0.2f) * (v.position.z / 0.2f);
        GIANT_CHECK(in < 1.2f);
        widest_x = std::max(widest_x, std::fabs(v.position.x));
        widest_z = std::max(widest_z, std::fabs(v.position.z));
    }
    GIANT_CHECK(widest_x > 0.36f && widest_z < 0.23f && faces_out(face));
    // Its end grain: the middle of the image at the trunk's middle, each point as far along its
    // way to the bark as it is on the trunk (so the rim, wide or narrow, lies on the image's ring
    // of bark, 0.5 / 1.1 from the middle), and on the same side.
    u32 rim = 0;
    for (const Vertex& v : face.vertices) {
        const float du = v.uv.u - 0.5f, dv = v.uv.v - 0.5f;
        const float dx = v.position.x - s.center.x, dz = v.position.z - s.center.z;
        const float far = std::sqrt(dx * dx + dz * dz), on_image = std::sqrt(du * du + dv * dv);
        if (far < 1e-4f) {
            GIANT_CHECK(on_image < 1e-4f);
            continue;
        }
        GIANT_CHECK(std::fabs(on_image - far / s.reach(std::atan2(dx, dz)) * 0.5f / k_grain_margin) < 1e-3f);
        GIANT_CHECK(du * dx + dv * dz > 0.999f * on_image * far);
        rim += std::fabs(on_image - 0.5f / k_grain_margin) < 1e-3f ? 1u : 0u;
    }
    GIANT_CHECK(rim >= k_chop_sides);
    // Its notch: one set for each way it opens, each following the outline (opening toward +X the
    // wedge's wood reaches the bark there, 0.4 out; a round band turned would stop at 0.3).
    const TriangleMesh wide = [&] {
        TriangleMesh w = tube(0.2f, 0.2f, 6.0f, 0.0f, 0.0f);
        for (Vertex& v : w.vertices) v.position.x *= 2.0f;
        return w;
    }();
    const ChopMeshes chop = make_chop_meshes(wide);
    GIANT_CHECK(chop.ok && chop.turns == k_chop_turns && chop.notches.size() == k_chop_turns * (k_chop_stages - 1));
    if (chop.ok && chop.turns == k_chop_turns) {
        const NotchMeshes& east = chop.notches[(k_chop_turns / 4) * (k_chop_stages - 1) + 5]; // toward +X, stage 6
        float far_x = 0.0f, least_x = 1.0f;
        for (const Vertex& v : east.wood.vertices) {
            far_x = std::max(far_x, v.position.x);
            least_x = std::min(least_x, v.position.x);
            GIANT_CHECK((v.position.x / 0.4f) * (v.position.x / 0.4f) + (v.position.z / 0.2f) * (v.position.z / 0.2f) < 1.25f);
        }
        GIANT_CHECK(far_x > 0.36f && least_x > -0.2f && faces_out(east.bark) && faces_out(east.wood));
    }
    // A round trunk's outline is its radius all round.
    const TrunkSection round = trunk_section(tube(0.3f, 0.3f, 6.0f, 0.0f, 0.0f), 1.1f);
    GIANT_CHECK(std::fabs(round.reach(1.0f) - 0.3f) < 0.01f && std::fabs(round.reach(4.0f) - 0.3f) < 0.01f);
}

GIANT_TEST("chop: a notch deepens stage by stage, opens toward +Z and stays in its band") {
    const TriangleMesh t = tube(0.3f, 0.2f, 6.0f);
    const TrunkSection low = trunk_section(t, 1.1f), high = trunk_section(t, 1.45f);
    float last_wood = 0.0f, last_bark = std::numeric_limits<float>::max();
    for (u32 stage = 1; stage < k_chop_stages; ++stage) {
        const NotchMeshes n = make_notch(low, high, stage);
        GIANT_CHECK(!n.bark.indices.empty() && !n.wood.indices.empty());
        GIANT_CHECK(faces_out(n.bark) && faces_out(n.wood));
        const float wood = area(n.wood), bark = area(n.bark);
        GIANT_CHECK(wood > last_wood && bark < last_bark);
        last_wood = wood;
        last_bark = bark;
        float lo = 0.0f, hi = 0.0f;
        heights(n.bark, lo, hi);
        GIANT_CHECK(lo >= 1.1f - 1e-5f && std::fabs(hi - 1.45f) < 1e-5f);
        heights(n.wood, lo, hi);
        GIANT_CHECK(std::fabs(lo - 1.1f) < 1e-5f && hi <= 1.45f);
        // The cut wood is all on the +Z side of the wedge's back, within the trunk.
        const float back = low.radius * (1.0f - 2.0f * k_chop_deepest * static_cast<float>(stage) / static_cast<float>(k_chop_stages - 1));
        for (const Vertex& v : n.wood.vertices) {
            GIANT_CHECK(v.position.z >= back - 0.02f);
            GIANT_CHECK(std::sqrt(v.position.x * v.position.x + v.position.z * v.position.z) <= low.radius * 1.03f); // (its outline: the bark's own, a little about the mean)
        }
        // The bark behind the wedge is whole: a point at -Z on the band's foot.
        bool behind = false;
        for (const Vertex& v : n.bark.vertices) behind = behind || (v.position.z < -0.9f * low.radius && v.position.y < 1.1f + 1e-5f);
        GIANT_CHECK(behind);
    }
    // The last stage before it falls is most of the way through.
    const NotchMeshes deep = make_notch(low, high, k_chop_stages - 1);
    float least = 1.0f;
    for (const Vertex& v : deep.wood.vertices) least = std::min(least, v.position.z);
    GIANT_CHECK(least < -0.6f * low.radius);
    // Bad numbers make nothing.
    GIANT_CHECK(make_notch(low, low, 1).bark.indices.empty());
    GIANT_CHECK(make_notch(TrunkSection{}, high, 1).bark.indices.empty());
    GIANT_CHECK(make_notch(low, high, 1, 1).bark.indices.empty());
}

GIANT_TEST("chop: an assembly tree's trunk gives a stump, a top, an open trunk and every notch") {
    for (const TreeKind kind : {TreeKind::broadleaf, TreeKind::conifer}) {
        const AssemblyTree tree = make_assembly_tree(kind, 7);
        const TriangleMesh& trunk = tree.wood.parts[0];
        const ChopMeshes c = make_chop_meshes(trunk);
        // (A set for each way the notch opens, of the trunk's own bark: a made-up ring turned to
        // any yaw stands in only for a trunk whose bark lies on it to a hundredth of its radius.)
        GIANT_CHECK(c.ok && c.notches.size() == c.turns * (k_chop_stages - 1) && (c.turns == 1 || c.turns == k_chop_turns));
        GIANT_CHECK(c.cut.radius > 0.5f * tree.trunk_radius && c.cut.radius < 1.2f * tree.trunk_radius);
        GIANT_CHECK(std::fabs(area(c.stump) + area(c.top) - area(trunk)) < 1e-3f * area(trunk));
        GIANT_CHECK(area(c.open) < area(trunk) && area(c.open) > area(trunk) - 2.0f * k_pi * c.cut.radius * k_chop_notch * 1.2f);
        float lo = 0.0f, hi = 0.0f;
        heights(c.stump, lo, hi);
        GIANT_CHECK(std::fabs(hi - k_chop_height) < 1e-5f);
        heights(c.top, lo, hi);
        GIANT_CHECK(std::fabs(lo - k_chop_height) < 1e-5f);
        GIANT_CHECK(c.stump_face.indices.size() == 3 * k_chop_sides && c.stump_face.vertices[0].normal.y == 1.0f);
        GIANT_CHECK(c.top_face.vertices[0].normal.y == -1.0f && faces_out(c.stump_face) && faces_out(c.top_face));
    }
    // A finely made round tube is its own ring: one set, turned.
    GIANT_CHECK(make_chop_meshes(tube(0.3f, 0.3f, 6.0f, 0.0f, 0.0f, 96, 60)).turns == 1);
    // A mesh the cut misses: nothing made.
    GIANT_CHECK(!make_chop_meshes(tube(0.3f, 0.2f, 1.2f)).ok);
    GIANT_CHECK(!make_chop_meshes(tube(0.3f, 0.2f, 6.0f), 1.1f, 0.35f, 1).ok);
    GIANT_CHECK(!make_chop_meshes(tube(0.3f, 0.2f, 6.0f), std::nanf("")).ok);
}

GIANT_TEST("chop: a trunk that is not round keeps its own bark round the notch") {
    // An oval trunk, half as wide again along x.
    TriangleMesh trunk = tube(0.3f, 0.3f, 6.0f, 0.0f, 0.0f, 48, 60);
    for (Vertex& v : trunk.vertices) v.position.x *= 1.5f;
    const ChopMeshes c = make_chop_meshes(trunk);
    GIANT_CHECK(c.ok && c.turns == k_chop_turns);
    const float band = area(slice_mesh(trunk, k_chop_height, k_chop_height + k_chop_notch));
    for (u32 turn = 0; turn < c.turns; ++turn) {
        float before = band;
        for (u32 stage = 1; stage < k_chop_stages; ++stage) {
            const TriangleMesh& bark = c.notches[turn * (k_chop_stages - 1) + stage - 1].bark;
            GIANT_CHECK(!bark.indices.empty());
            // Every corner lies on the trunk itself (the made-up ring stood out past it), in the band.
            float off = 0.0f, lo = 0.0f, hi = 0.0f;
            for (const Vertex& v : bark.vertices) {
                const float x = v.position.x / 1.5f;
                off = std::max(off, std::fabs(std::sqrt(x * x + v.position.z * v.position.z) - 0.3f));
            }
            heights(bark, lo, hi);
            GIANT_CHECK(off < 2e-3f && lo > k_chop_height - 1e-4f && hi < k_chop_height + k_chop_notch + 1e-4f);
            // It is the trunk's mesh, not a ring made up, and with its wood it is closed: every
            // edge only one triangle has lies at the band's foot or its top, where the trunk
            // goes on (a made-up wood face left gaps of centimetres to the real bark).
            GIANT_CHECK(bark.indices.size() > 3 * 4 * k_chop_sides);
            const TriangleMesh& wood = c.notches[turn * (k_chop_stages - 1) + stage - 1].wood;
            GIANT_CHECK(!wood.indices.empty());
            std::map<std::pair<std::array<i64, 3>, std::array<i64, 3>>, int> edges;
            const auto key = [](const Vec3& p) {
                return std::array<i64, 3>{std::llround(p.x * 2e4), std::llround(p.y * 2e4), std::llround(p.z * 2e4)};
            };
            for (const TriangleMesh* m : {&bark, &wood}) {
                for (usize t = 0; t + 2 < m->indices.size(); t += 3) {
                    for (u32 k = 0; k < 3; ++k) {
                        auto a = key(m->vertices[m->indices[t + k]].position);
                        auto b = key(m->vertices[m->indices[t + (k + 1) % 3]].position);
                        if (a == b) continue;
                        if (b < a) std::swap(a, b);
                        ++edges[{a, b}];
                    }
                }
            }
            u32 open_edges = 0;
            const auto on_rim = [](i64 y) {
                return std::llabs(y - std::llround(k_chop_height * 2e4)) <= 1 ||
                       std::llabs(y - std::llround((k_chop_height + k_chop_notch) * 2e4)) <= 1;
            };
            for (const auto& [e, count] : edges) {
                if (count == 1 && !(on_rim(e.first[1]) && on_rim(e.second[1]))) ++open_edges;
            }
            GIANT_CHECK(open_edges == 0);
            // And the wedge takes more of it stage by stage.
            const float left = area(bark);
            GIANT_CHECK(left < before);
            before = left;
        }
        GIANT_CHECK(before < 0.9f * band && before > 0.3f * band);
    }
}

GIANT_TEST("chop: a cut trunk's edges stay in place when it is simplified, so the notch's band still meets it") {
    // A bumpy trunk of many triangles: simplified to centimetres, its cut edges would wander.
    TriangleMesh trunk = tube(0.3f, 0.25f, 6.0f, 0.0f, 0.0f, 96, 240);
    for (Vertex& v : trunk.vertices) {
        const float bump = 1.0f + 0.04f * std::sin(40.0f * v.position.y) * std::sin(9.0f * std::atan2(v.position.z, v.position.x));
        v.position.x *= bump;
        v.position.z *= bump;
    }
    const ChopMeshes c = make_chop_meshes(trunk);
    GIANT_CHECK(c.ok);
    const std::vector<u8> locks = locks_at(c.open, c.cut.center.y, c.over.center.y);
    usize on_cut = 0;
    for (const u8 l : locks) on_cut += l != 0;
    GIANT_CHECK(on_cut >= 2 * 96);
    const auto missing = [&](const TriangleMesh& simple) {
        usize gone = 0;
        for (usize v = 0; v < c.open.vertices.size(); ++v) {
            if (locks[v] == 0) continue;
            const Vec3 p = c.open.vertices[v].position;
            bool found = false;
            for (const Vertex& s : simple.vertices) {
                const Vec3 d = s.position - p;
                if (dot(d, d) < 1e-10f) {
                    found = true;
                    break;
                }
            }
            gone += !found;
        }
        return gone;
    };
    const TriangleMesh held = simplify_part(c.open, 0.05f, 0, locks);
    const TriangleMesh loose = simplify_part(c.open, 0.05f);
    GIANT_CHECK(held.indices.size() * 4 < c.open.indices.size()); // (still simplified)
    GIANT_CHECK(missing(held) == 0);
    GIANT_CHECK(missing(loose) > 0); // (what the lock is for)
    // A band's open edges are found: its foot and top rings and the wedge's lips, nothing inside.
    const TriangleMesh& bark = c.notches[3].bark;
    const std::vector<u8> edges = locks_on_edges(bark);
    usize open = 0;
    for (const u8 l : edges) open += l != 0;
    GIANT_CHECK(edges.size() == bark.vertices.size() && open > 0 && open < bark.vertices.size());
}

GIANT_TEST("chop: a snapped trunk's splinters stand out of the whole section, inside the bark, no farther than they may") {
    const TriangleMesh trunk = tube(0.4f, 0.1f, 9.0f, 0.1f, -0.05f);
    const TrunkSection at = trunk_section(trunk, 1.1f);
    GIANT_CHECK(at.found);
    if (!(at.found)) return;
    for (const bool up : {true, false}) {
        const TriangleMesh m = make_splinters(at, up);
        GIANT_CHECK(m.indices.size() / 3 > k_splinters * 12 && m.indices.size() / 3 < 600);
        float longest = 0.0f;
        std::array<bool, 8> round{}; // splinters all the way round
        for (const Vertex& v : m.vertices) {
            GIANT_CHECK(std::isfinite(v.position.x + v.position.y + v.position.z + v.normal.x + v.uv.u + v.uv.v));
            GIANT_CHECK(std::fabs(length(v.normal) - 1.0f) < 1e-3f);
            const Vec3 d = v.position - at.center;
            const float along = up ? d.y : -d.y;
            GIANT_CHECK(along >= -1e-4f && along <= k_splinter_reach * at.radius + 1e-4f);
            longest = std::max(longest, along);
            const float across = std::sqrt(d.x * d.x + d.z * d.z);
            GIANT_CHECK(across < at.radius * 1.6f && (along > 1e-3f || across < 1.01f * at.reach(std::atan2(d.x, d.z))));
            if (along > 0.1f * at.radius && across > 0.6f * at.radius) {
                round[static_cast<usize>((std::atan2(d.x, d.z) + k_pi) / (2.0f * k_pi) * 7.999f)] = true;
            }
        }
        GIANT_CHECK(longest > at.radius && faces_out(m));
        // Only the rim holds on: a few corners, all on the bark.
        const std::vector<u8> locks = locks_on_face(m);
        usize held = 0;
        for (usize v = 0; v < locks.size(); ++v) {
            if (locks[v] == 0) continue;
            ++held;
            const Vec3 d = m.vertices[v].position - at.center;
            GIANT_CHECK(std::fabs(d.y) < 1e-4f && std::fabs(std::sqrt(d.x * d.x + d.z * d.z) - at.reach(std::atan2(d.x, d.z))) < 0.01f * at.radius);
        }
        GIANT_CHECK(held >= k_chop_sides && held <= 2 * k_chop_sides);
        for (const bool there : round) GIANT_CHECK(there);
        // The same every time.
        const TriangleMesh twice = make_splinters(at, up);
        GIANT_CHECK(twice.vertices.size() == m.vertices.size() && twice.vertices.back().position == m.vertices.back().position);
    }
    GIANT_CHECK(make_splinters(TrunkSection{}, true).indices.empty());
}

GIANT_TEST("chop: splinters keep inside the bark of a trunk that is not round") {
    TrunkSection at;
    at.center = {0.2f, 1.1f, -0.1f};
    at.radius = 0.4f;
    at.found = true;
    for (u32 k = 0; k < k_outline_steps; ++k) { // an oval, fluted
        const float a = 2.0f * k_pi * static_cast<float>(k) / static_cast<float>(k_outline_steps);
        at.outline[k] = 0.4f * (1.0f + 0.3f * std::cos(2.0f * a) + 0.1f * std::cos(8.0f * a));
    }
    for (const bool up : {true, false}) {
        const TriangleMesh m = make_splinters(at, up);
        GIANT_CHECK(!m.indices.empty() && faces_out(m));
        for (const Vertex& v : m.vertices) {
            const Vec3 d = v.position - at.center;
            if (std::fabs(d.y) > 1e-4f) continue;
            GIANT_CHECK(std::sqrt(d.x * d.x + d.z * d.z) < 1.005f * at.reach(std::atan2(d.x, d.z)));
        }
    }
}

GIANT_TEST("chop: a felled trunk breaks where it stands alone, under its crown, into parts that meet") {
    for (const TreeKind kind : {TreeKind::broadleaf, TreeKind::conifer}) {
        for (u32 seed = 1; seed <= 6; ++seed) {
            const AssemblyTree tree = make_assembly_tree(kind, seed);
            const TriangleMesh& trunk = tree.wood.parts[0];
            const ChopMeshes c = make_chop_meshes(trunk);
            std::vector<float> limbs;
            for (const AssemblyPlacement& at : tree.wood.placements) {
                if (at.part != 0) limbs.push_back(at.position.y);
            }
            const BreakMeshes b = make_break_meshes(trunk, c.cut, limbs);
            GIANT_CHECK(b.ok);
            if (!b.ok) continue;
            const float at = b.at.center.y;
            float lo = 0.0f, hi = 0.0f, top = 0.0f;
            heights(trunk, lo, top);
            GIANT_CHECK(at > k_chop_height + 0.5f && at <= k_break_share * top + 1e-4f);
            const usize under = static_cast<usize>(std::count_if(limbs.begin(), limbs.end(), [&](float y) { return y < at; }));
            GIANT_CHECK(under <= limbs.size() / 10 + 1);
            GIANT_CHECK(std::fabs(area(b.butt) + area(b.crown) - area(c.top)) < 1e-3f * area(c.top));
            heights(b.butt, lo, hi);
            GIANT_CHECK(std::fabs(lo - k_chop_height) < 1e-5f && std::fabs(hi - at) < 1e-5f);
            heights(b.crown, lo, hi);
            GIANT_CHECK(std::fabs(lo - at) < 1e-5f);
            // The ends close the trunk: about its bark there.
            GIANT_CHECK(b.at.radius < c.cut.radius && b.at.radius > 0.25f * c.cut.radius);
        }
    }
    // A leaning pole is followed off its foot's axis; the section is where it stands.
    TriangleMesh pole = tube(0.3f, 0.2f, 12.0f, 0.0f, 0.0f, 24, 48);
    for (Vertex& v : pole.vertices) v.position.x += 0.5f * v.position.y;
    const ChopMeshes c = make_chop_meshes(pole);
    const BreakMeshes b = make_break_meshes(pole, c.cut);
    GIANT_CHECK(c.ok && b.ok && std::fabs(b.at.center.y - 0.42f * 12.0f) < 1e-3f && std::fabs(b.at.center.x - 0.5f * b.at.center.y) < 0.02f);
    // However it leans, or beside the axis, though that passes by its bark: the whole trunk is found.
    for (int k = 0; k <= 32; ++k) { // (to 39 degrees: past that it leaves trunk_section's reach)
        TriangleMesh leans = tube(0.3f, 0.15f, 14.0f, k % 2 == 0 ? 0.0f : 0.3f, 0.0f, 24, 48);
        const float lean = 0.025f * static_cast<float>(k);
        for (Vertex& v : leans.vertices) v.position.x += lean * v.position.y;
        const TrunkSection low = trunk_section(leans, 1.1f);
        GIANT_CHECK(low.found && low.radius > 0.27f && low.radius < 0.3f);
        const std::optional<TrunkSection> breaks = break_section(leans, low);
        GIANT_CHECK(breaks && std::fabs(breaks->center.y - 0.42f * 14.0f) < 1e-3f);
    }
    // Forked from 3 m up it breaks under the fork; with its branches from low down, or cut to a post, not at all.
    TriangleMesh fork = tube(0.3f, 0.3f, 3.0f, 0.0f, 0.0f, 24, 12);
    for (const float side : {-1.0f, 1.0f}) {
        TriangleMesh limb = tube(0.2f, 0.1f, 9.0f, 0.0f, 0.0f, 24, 36);
        const u32 base = static_cast<u32>(fork.vertices.size());
        for (Vertex v : limb.vertices) {
            v.position.x += side * (0.25f + 0.3f * v.position.y);
            v.position.y += 3.0f;
            fork.vertices.push_back(v);
        }
        for (const u32 i : limb.indices) fork.indices.push_back(base + i);
    }
    const TrunkSection cut = trunk_section(fork, 1.1f);
    const std::optional<TrunkSection> under = break_section(fork, cut);
    GIANT_CHECK(under && under->center.y > 2.0f && under->center.y <= 3.0f);
    GIANT_CHECK(!break_section(pole, c.cut, std::vector<float>(20, 1.5f)));
    GIANT_CHECK(!break_section(tube(0.3f, 0.2f, 2.0f), trunk_section(tube(0.3f, 0.2f, 2.0f), 1.1f)));
    GIANT_CHECK(!break_section(pole, TrunkSection{}));
}
