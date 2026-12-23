#include "giant/geometry/assembly.h"
#include "giant/geometry/clusters.h"

#include "giant_test.h"

#include <chrono>
#include <cmath>
#include <cstdio>

using namespace giant;
using namespace giant::geometry;

namespace {

TriangleMesh one_triangle() {
    TriangleMesh m;
    Vertex a, b, c;
    a.position = {0.0f, 0.0f, 0.0f};
    b.position = {1.0f, 0.0f, 0.0f};
    c.position = {0.0f, 1.0f, 0.0f};
    for (Vertex* v : {&a, &b, &c}) v->normal = {0.0f, 0.0f, 1.0f};
    m.vertices = {a, b, c};
    m.indices = {0, 1, 2};
    return m;
}

// A finely cut flat square, `n` quads a side, 1 m across: simplifies to two triangles.
TriangleMesh grid(u32 n) {
    TriangleMesh m;
    for (u32 j = 0; j <= n; ++j) {
        for (u32 i = 0; i <= n; ++i) {
            Vertex v;
            v.position = {static_cast<float>(i) / static_cast<float>(n), static_cast<float>(j) / static_cast<float>(n), 0.0f};
            v.normal = {0.0f, 0.0f, 1.0f};
            v.uv = {v.position.x, v.position.y};
            m.vertices.push_back(v);
        }
    }
    for (u32 j = 0; j < n; ++j) {
        for (u32 i = 0; i < n; ++i) {
            const u32 a = j * (n + 1) + i;
            for (const u32 k : {a, a + 1, a + n + 2, a, a + n + 2, a + n + 1}) m.indices.push_back(k);
        }
    }
    return m;
}

bool near(const Vec3& a, const Vec3& b, float e = 1e-4f) { return length(a - b) <= e; }

} // namespace

GIANT_TEST("assembly: a placement moves, turns and scales a part, normals kept true") {
    const TriangleMesh t = one_triangle();
    AssemblyPlacement at;
    at.position = {10.0f, 0.0f, 0.0f};
    at.rotation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi * 0.5f); // +Z -> +X
    at.scale = {2.0f, 1.0f, 1.0f};
    TriangleMesh out;
    place_part(t, at, out);
    GIANT_CHECK(out.vertices.size() == 3 && out.indices.size() == 3);
    GIANT_CHECK(near(out.vertices[1].position, {10.0f, 0.0f, -2.0f}));
    GIANT_CHECK(near(out.vertices[0].normal, {1.0f, 0.0f, 0.0f}));
    // A mirroring scale keeps the triangle facing out (winding flipped back).
    AssemblyPlacement mirror;
    mirror.scale = {-1.0f, 1.0f, 1.0f};
    TriangleMesh m;
    place_part(t, mirror, m);
    const Vec3 face = cross(m.vertices[m.indices[1]].position - m.vertices[m.indices[0]].position,
                            m.vertices[m.indices[2]].position - m.vertices[m.indices[0]].position);
    GIANT_CHECK(dot(face, m.vertices[0].normal) > 0.0f);
    GIANT_CHECK(m.vertices[0].bitangent_sign < 0.0f);
}

GIANT_TEST("assembly: parts simplify to their far error, leaves merge two by two") {
    const TriangleMesh fine = grid(32);
    const TriangleMesh flat = simplify_part(fine, 0.01f);
    GIANT_CHECK(flat.indices.size() / 3 < 64); // 2048 triangles of a flat square: almost none needed
    GIANT_CHECK(!flat.indices.empty());
    // An error of 0 keeps it whole.
    GIANT_CHECK(simplify_part(fine, 0.0f).indices.size() == fine.indices.size());
    // Leaves: separate quads 5 cm apart in a row; at 1 m of error they merge down a lot, at 1 mm not at all.
    TriangleMesh leaves;
    for (u32 l = 0; l < 64; ++l) {
        TriangleMesh q = grid(1);
        AssemblyPlacement at;
        at.position = {0.05f * static_cast<float>(l), 0.0f, 0.0f};
        at.scale = {0.04f, 0.04f, 1.0f};
        place_part(q, at, leaves);
    }
    const TriangleMesh fewer = simplify_part(leaves, 1.0f, 2);
    const TriangleMesh same = simplify_part(leaves, 0.001f, 2);
    GIANT_CHECK(same.indices.size() == leaves.indices.size());
    GIANT_CHECK(fewer.indices.size() * 4 <= leaves.indices.size());
    GIANT_CHECK(fewer.indices.size() % 6 == 0); // whole leaves
    // A part placed bigger is simplified finer: within the error once placed.
    const auto far_triangles = [&](float scale) {
        Assembly a;
        a.parts = {leaves};
        a.leaf_triangles = {2};
        a.far_error = 0.05f;
        AssemblyPlacement at;
        at.scale = {scale, scale, scale};
        a.placements = {at};
        return assembly_far_mesh(a).indices.size();
    };
    GIANT_CHECK(far_triangles(100.0f) > far_triangles(1.0f));
    GIANT_CHECK(far_triangles(100.0f) == leaves.indices.size()); // 0.5 mm in its own space: none merge
}

GIANT_TEST("assembly: the file reads back what was written, and refuses what is wrong") {
    AssemblyFile f;
    f.far_error = 0.02f; // (not the default: written)
    f.parts = {{"trunk", "trunk.glb", "bark"}, {"spray a", "leaves/spray a.glb", "leaf"}};
    AssemblyPlacement p;
    p.part = 1;
    p.position = {1.5f, 2.0f, -3.25f};
    p.rotation = normalize(Quat{0.1f, 0.2f, 0.3f, 0.9f});
    p.scale = {0.8f, 0.8f, 0.8f};
    f.placements = {{0, {}, {}, {1.0f, 1.0f, 1.0f}}, p};
    const std::string text = write_assembly_file(f);
    const AssemblyFileResult back = parse_assembly_file(text);
    GIANT_CHECK(back.error.empty());
    GIANT_CHECK(back.file == f);
    GIANT_CHECK((assembly_materials(f) == std::vector<std::string>{"bark", "leaf"}));
    // Comments and blank lines.
    GIANT_CHECK(parse_assembly_file("# a tree\nassembly 1\n\npart t t.glb # the trunk\nplace t 0 0 0 0 0 0 1 1 1 1\n").error.empty());
    // A '#' in quotes is the name's; one after it still starts a comment.
    const AssemblyFileResult hashed = parse_assembly_file("assembly 1\npart \"a#b\" m.glb # trunk\nplace \"a#b\" 0 0 0 0 0 0 1 1 1 1\n");
    GIANT_CHECK(hashed.error.empty() && hashed.file.parts.size() == 1 && hashed.file.parts[0].name == "a#b");
    // A name with a quote or a line break is written so it reads back (as '_').
    AssemblyFile odd;
    odd.parts = {{"x\"y", "m.glb", ""}, {"two\nlines", "n.glb", ""}};
    odd.placements = {{0, {}, {}, {1.0f, 1.0f, 1.0f}}, {1, {}, {}, {1.0f, 1.0f, 1.0f}}};
    const AssemblyFileResult odd_back = parse_assembly_file(write_assembly_file(odd));
    GIANT_CHECK(odd_back.error.empty() && odd_back.file.parts.size() == 2 && odd_back.file.parts[0].name == "x_y");
    for (const char* bad : {"", "assembly 2\n", "part t t.glb\n", "assembly 1\nplace t 0 0 0 0 0 0 1 1 1\n",
                            "assembly 1\npart t t.glb\npart t u.glb\n", "assembly 1\npart t t.glb\nplace t 0 0 0 0 0 0 0 1 1 1\n",
                            "assembly 1\npart t t.glb\nplace t 0 0 0 0 0 0 1 1 0 1\n", "assembly 1\nfar_error -1\n",
                            "assembly 1\npart t t.glb\nplace t 0 0 x 0 0 0 1 1 1 1\n", "assembly 1\nleaf t\n",
                            "assembly 1\npart \"t t.glb\n", "assembly 1\npart \"a\"b m.glb\n"}) {
        const AssemblyFileResult r = parse_assembly_file(bad);
        GIANT_CHECK(!r.error.empty());
        GIANT_CHECK(r.file.parts.empty() && r.file.placements.empty());
    }
}

GIANT_TEST("assembly: a tree as parts stores far less than it draws, and its far mesh is small") {
    for (const TreeKind kind : {TreeKind::broadleaf, TreeKind::conifer}) {
        const auto start = std::chrono::steady_clock::now();
        const AssemblyTree tree = make_assembly_tree(kind, 5);
        const auto made = std::chrono::steady_clock::now();
        GIANT_CHECK(tree.height > 9.0f && tree.height < 20.0f);
        GIANT_CHECK(tree.wood.placements.size() == tree.leaves.placements.size() + 1); // (the trunk)
        GIANT_CHECK(tree.leaves.placements.size() > 40);
        usize stored = 0, drawn = 0;
        for (const Assembly* a : {&tree.wood, &tree.leaves}) {
            for (const TriangleMesh& p : a->parts) stored += p.indices.size() / 3;
            for (const AssemblyPlacement& at : a->placements) drawn += a->parts[at.part].indices.size() / 3;
        }
        std::vector<u32> kept;
        const TriangleMesh far_leaves = assembly_far_mesh(tree.leaves, &kept);
        const TriangleMesh far_wood = assembly_far_mesh(tree.wood);
        const auto far = std::chrono::steady_clock::now();
        const AssemblyBounds bounds = assembly_bounds(tree.leaves);
        std::printf("assembly tree %s: %.1f m, %zu placements; stores %zu triangles, draws %zu near; far mesh: wood %zu, "
                    "leaves %zu; bounds r %.1f; made %.0f ms, far %.0f ms\n",
                    to_string(kind), static_cast<double>(tree.height), tree.leaves.placements.size(), stored, drawn,
                    far_wood.indices.size() / 3, far_leaves.indices.size() / 3, static_cast<double>(bounds.radius),
                    std::chrono::duration<double, std::milli>(made - start).count(),
                    std::chrono::duration<double, std::milli>(far - made).count());
        GIANT_CHECK(stored * 10 < drawn);             // a part stored once, drawn many times
        GIANT_CHECK(far_leaves.indices.size() / 3 < drawn / 2); // the far mesh merges
        GIANT_CHECK(bounds.radius > tree.height * 0.3f && bounds.radius < tree.height * 1.5f);
        // The far mesh clusters as any mesh does.
        const ClusterMesh c = build_piece_clusters(far_leaves, tree.leaves.leaf_triangles[0]);
        GIANT_CHECK(!c.clusters.empty());
    }
}

GIANT_TEST("assembly: the same seed gives the same assembly") {
    const AssemblyTree a = make_assembly_tree(TreeKind::broadleaf, 9);
    const AssemblyTree b = make_assembly_tree(TreeKind::broadleaf, 9);
    GIANT_CHECK(a.leaves.placements == b.leaves.placements);
    GIANT_CHECK(a.wood.parts[1].indices == b.wood.parts[1].indices);
}

GIANT_TEST("assembly: a pack's twig of separate leaves is found as pieces, stalks with their blades") {
    // Eight leaves as a pack makes them: a blade of four triangles round a middle corner (its
    // corners shared by place, not by index: a seam down it) and a stalk of one beside it, the
    // stalks all first in the file and the blades after.
    TriangleMesh twig;
    const auto corner = [&](Vec3 p) {
        Vertex v;
        v.position = p;
        v.normal = {0.0f, 1.0f, 0.0f};
        twig.vertices.push_back(v);
        return static_cast<u32>(twig.vertices.size() - 1);
    };
    const auto at = [](u32 leaf) { return Vec3{0.3f * static_cast<float>(leaf), 0.0f, 0.1f * static_cast<float>(leaf % 3)}; };
    for (u32 leaf = 0; leaf < 8; ++leaf) {
        const Vec3 o = at(leaf) + Vec3{0.0f, 0.0f, -0.08f};
        for (const Vec3 d : {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.01f, 0.0f, 0.03f}, Vec3{-0.01f, 0.0f, 0.03f}}) twig.indices.push_back(corner(o + d));
    }
    for (u32 leaf = 0; leaf < 8; ++leaf) {
        const Vec3 o = at(leaf);
        const Vec3 rim[4] = {{0.05f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.05f}, {-0.05f, 0.0f, 0.0f}, {0.0f, 0.0f, -0.05f}};
        for (u32 k = 0; k < 4; ++k) {
            twig.indices.push_back(corner(o)); // (each triangle its own corners: joined by place alone)
            twig.indices.push_back(corner(o + rim[k]));
            twig.indices.push_back(corner(o + rim[(k + 1) % 4]));
        }
    }
    TriangleMesh pieces = twig;
    GIANT_CHECK(leaf_pieces(pieces) == 5 && pieces.indices.size() == twig.indices.size());
    // Each row of five: one leaf's blade and its own stalk (all within a leaf's reach of its middle).
    for (u32 piece = 0; piece < 8; ++piece) {
        Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
        for (u32 k = 0; k < 15; ++k) {
            const Vec3& p = pieces.vertices[pieces.indices[15 * piece + k]].position;
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        GIANT_CHECK(hi.x - lo.x < 0.11f && hi.z - lo.z < 0.14f);
    }
    // As pieces it merges two by two; as a surface it kept every leaf.
    const TriangleMesh far = simplify_part(pieces, 0.5f, 5);
    GIANT_CHECK(far.indices.size() % 15 == 0 && far.indices.size() <= pieces.indices.size() / 2);
    // And a twig that small has coarser levels of its own, down to a few leaves (a mesh of one
    // group of pieces had none: a crown of such twigs drew every leaf at any distance).
    const ClusterMesh levels = build_piece_clusters(pieces, 5);
    u32 coarsest = 0;
    for (const Cluster& c : levels.clusters) {
        if (levels.groups[c.group].depth + 1 == levels.levels) coarsest += c.triangle_count;
    }
    GIANT_CHECK(levels.levels >= 2 && coarsest <= 5 * k_piece_fewest && coarsest >= 5);
    // Not a twig of leaves: one joined surface, leaves of unlike counts, leaves too big.
    TriangleMesh sheet = grid(4);
    GIANT_CHECK(leaf_pieces(sheet) == 0);
    TriangleMesh odd = twig;
    odd.indices.resize(odd.indices.size() - 3); // (a blade one triangle short)
    const std::vector<u32> before = odd.indices;
    GIANT_CHECK(leaf_pieces(odd) == 0 && odd.indices == before);
    // Two leaves grown into each other among the rest: refused (the far mesh must not take one
    // double leaf for the size of all), as is a part of a single leaf.
    TriangleMesh grown = twig;
    grown.vertices[grown.indices[3 * 8 + 1]].position = grown.vertices[grown.indices[3 * 8 + 12 + 1]].position;
    GIANT_CHECK(leaf_pieces(grown) == 0);
    TriangleMesh single = twig;
    single.indices.erase(single.indices.begin() + 3 * 8 + 12, single.indices.end());
    single.indices.erase(single.indices.begin() + 3, single.indices.begin() + 3 * 8);
    GIANT_CHECK(leaf_pieces(single) == 0);
    TriangleMesh big = twig;
    GIANT_CHECK(leaf_pieces(big, 4) == 0);
}
