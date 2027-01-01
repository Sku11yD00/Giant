#include "giant/geometry/clusters.h"
#include "giant/geometry/tree.h"

#include "giant_test.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>

using namespace giant;
using namespace giant::geometry;

namespace {

// The area of every triangle, in square metres.
double area(const TriangleMesh& mesh) {
    double sum = 0.0;
    for (usize i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const Vec3& a = mesh.vertices[mesh.indices[i]].position;
        const Vec3 n = cross(mesh.vertices[mesh.indices[i + 1]].position - a, mesh.vertices[mesh.indices[i + 2]].position - a);
        sum += 0.5 * static_cast<double>(length(n));
    }
    return sum;
}

// Triangles of the coarsest level (the cut drawn when the tree is a dot).
u32 coarsest_triangles(const ClusterMesh& clusters) {
    u32 count = 0;
    for (const Cluster& c : clusters.clusters) {
        if (is_root_group(clusters.groups[c.group])) count += c.triangle_count;
    }
    return count;
}

bool sane(const TriangleMesh& mesh) {
    if (mesh.indices.empty() || mesh.indices.size() % 3 != 0) return false;
    for (const u32 i : mesh.indices) {
        if (i >= mesh.vertices.size()) return false;
    }
    for (const Vertex& v : mesh.vertices) {
        if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) || !std::isfinite(v.position.z)) return false;
        if (std::fabs(length(v.normal) - 1.0f) > 1e-3f) return false;
    }
    return true;
}

} // namespace

GIANT_TEST("tree: kinds by name") {
    GIANT_CHECK(tree_kind_from_string("broadleaf") == TreeKind::broadleaf);
    GIANT_CHECK(tree_kind_from_string("conifer") == TreeKind::conifer);
    GIANT_CHECK(!tree_kind_from_string("palm"));
    GIANT_CHECK(std::string_view(to_string(TreeKind::conifer)) == "conifer");
}

GIANT_TEST("tree: dense close up, a few hundred triangles far away") {
    for (const TreeKind kind : {TreeKind::broadleaf, TreeKind::conifer}) {
        const auto start = std::chrono::steady_clock::now();
        const TreeMeshes tree = make_tree(kind, 7);
        const auto made = std::chrono::steady_clock::now();
        GIANT_CHECK(sane(tree.wood));
        GIANT_CHECK(sane(tree.leaves));
        const ClusterMesh wood = build_clusters(tree.wood);
        const ClusterMesh leaves = build_piece_clusters(tree.leaves, tree.leaf_triangles); // (as the editor does)
        u32 largest = 0, smallest = k_cluster_max_triangles;
        for (const Cluster& c : leaves.clusters) {
            largest = std::max(largest, c.triangle_count);
            smallest = std::min(smallest, c.triangle_count);
        }
        GIANT_CHECK(!leaves.clusters.empty() && smallest >= 1 && largest <= k_cluster_max_triangles);
        const auto built = std::chrono::steady_clock::now();
        const u32 wood_tris = static_cast<u32>(tree.wood.indices.size() / 3);
        const u32 leaf_tris = static_cast<u32>(tree.leaves.indices.size() / 3);
        std::printf("tree %s: %.1f m tall, crown %.1f m, %u leaves; wood %u triangles (coarsest %u, %u levels), "
                    "leaves %u (coarsest %u, %u levels); leaf area %.0f m2; made in %.0f ms, clusters %.0f ms\n",
                    to_string(kind), static_cast<double>(tree.height), static_cast<double>(tree.crown_radius),
                    tree.leaf_count, wood_tris, coarsest_triangles(wood), wood.levels, leaf_tris,
                    coarsest_triangles(leaves), leaves.levels, area(tree.leaves),
                    std::chrono::duration<double, std::milli>(made - start).count(),
                    std::chrono::duration<double, std::milli>(built - made).count());
        GIANT_CHECK(tree.height > 9.0f && tree.height < 20.0f);
        GIANT_CHECK(tree.leaf_count > 15000);
        GIANT_CHECK(leaf_tris > 50000);
        // Far away it is a few hundred triangles, not tens of thousands.
        GIANT_CHECK(coarsest_triangles(leaves) * 50 < leaf_tris);
        GIANT_CHECK(coarsest_triangles(wood) * 10 < wood_tris);
    }
}

GIANT_TEST("tree: the same seed gives the same tree") {
    const TreeMeshes a = make_tree(TreeKind::broadleaf, 3);
    const TreeMeshes b = make_tree(TreeKind::broadleaf, 3);
    const TreeMeshes c = make_tree(TreeKind::broadleaf, 4);
    GIANT_CHECK(a.leaves.indices == b.leaves.indices && a.wood.vertices.size() == b.wood.vertices.size());
    bool same = true;
    for (usize i = 0; i < a.leaves.vertices.size(); ++i) {
        same = same && a.leaves.vertices[i].position == b.leaves.vertices[i].position;
    }
    GIANT_CHECK(same);
    GIANT_CHECK(c.leaves.vertices.size() != a.leaves.vertices.size() || c.leaves.vertices[10].position != a.leaves.vertices[10].position);
}

namespace {

// How much of a side view (looking along +Z) the triangles cover, on a grid of `cell` metres
// (one pixel at some distance): the share of the tree's own box covered.
double coverage(const std::vector<Vertex>& vertices, const std::vector<u32>& triangles, float cell, float half, float top) {
    const i32 w = static_cast<i32>(std::ceil(2.0f * half / cell));
    const i32 h = static_cast<i32>(std::ceil((top + 0.5f) / cell));
    std::vector<u8> hit(static_cast<usize>(w) * static_cast<usize>(h), 0);
    for (usize i = 0; i + 2 < triangles.size(); i += 3) {
        const Vec3& a = vertices[triangles[i]].position;
        const Vec3& b = vertices[triangles[i + 1]].position;
        const Vec3& c = vertices[triangles[i + 2]].position;
        const float x0 = std::min({a.x, b.x, c.x}), x1 = std::max({a.x, b.x, c.x});
        const float y0 = std::min({a.y, b.y, c.y}), y1 = std::max({a.y, b.y, c.y});
        const i32 i0 = std::max(0, static_cast<i32>(std::floor((x0 + half) / cell)));
        const i32 i1 = std::min(w - 1, static_cast<i32>(std::floor((x1 + half) / cell)));
        const i32 j0 = std::max(0, static_cast<i32>(std::floor((y0 + 0.5f) / cell)));
        const i32 j1 = std::min(h - 1, static_cast<i32>(std::floor((y1 + 0.5f) / cell)));
        const float area2 = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::fabs(area2) < 1e-12f) continue;
        for (i32 j = j0; j <= j1; ++j) {
            for (i32 k = i0; k <= i1; ++k) {
                // The pixel's centre inside the triangle (either winding).
                const float px = (static_cast<float>(k) + 0.5f) * cell - half;
                const float py = (static_cast<float>(j) + 0.5f) * cell - 0.5f;
                const float e0 = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
                const float e1 = (c.x - b.x) * (py - b.y) - (c.y - b.y) * (px - b.x);
                const float e2 = (a.x - c.x) * (py - c.y) - (a.y - c.y) * (px - c.x);
                if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0)) {
                    hit[static_cast<usize>(j) * static_cast<usize>(w) + static_cast<usize>(k)] = 1;
                }
            }
        }
    }
    usize n = 0;
    for (const u8 v : hit) n += v;
    return static_cast<double>(n) / static_cast<double>(hit.size());
}

std::vector<u32> cut_triangles(const ClusterMesh& mesh, float distance, float pixels_per_unit) {
    LodView view;
    view.position = {0.0f, -6.0f, distance};
    view.pixels_per_unit = pixels_per_unit;
    std::vector<u32> chosen;
    select_clusters(mesh, view, chosen);
    std::vector<u32> out;
    for (const u32 c : chosen) {
        const Cluster& cluster = mesh.clusters[c];
        out.insert(out.end(), mesh.indices.begin() + cluster.first_index,
                   mesh.indices.begin() + cluster.first_index + cluster.triangle_count * 3);
    }
    return out;
}

} // namespace

GIANT_TEST("tree: far away its leaves cover about as much as close up") {
    const float ppu = 935.0f; // 1080 pixels high, 60 degrees
    for (const TreeKind kind : {TreeKind::broadleaf, TreeKind::conifer}) {
        const TreeMeshes tree = make_tree(kind, 7);
        const ClusterMesh leaves = build_piece_clusters(tree.leaves, kind == TreeKind::conifer ? 2 : 4);
        std::vector<u32> all;
        for (const Cluster& c : leaves.clusters) {
            if (leaves.groups[c.group].depth == 0) {
                all.insert(all.end(), leaves.indices.begin() + c.first_index, leaves.indices.begin() + c.first_index + c.triangle_count * 3);
            }
        }
        for (const float d : {10.0f, 40.0f, 100.0f, 200.0f, 350.0f}) {
            const std::vector<u32> cut = cut_triangles(leaves, d, ppu);
            const float cell = d / ppu;
            const double full = coverage(leaves.vertices, all, cell, tree.crown_radius + 0.5f, tree.height);
            const double drawn = coverage(leaves.vertices, cut, cell, tree.crown_radius + 0.5f, tree.height);
            std::printf("tree %s at %.0f m: %zu of %zu leaf triangles, covers %.3f (all of them %.3f)\n", to_string(kind),
                        static_cast<double>(d), cut.size() / 3, all.size() / 3, drawn, full);
            // Neither bald nor a solid blob: about the cover of all its leaves (fewer, larger
            // ones overlap less, so a little more).
            GIANT_CHECK(drawn > 0.8 * full && drawn < 1.8 * full);
            // And far fewer triangles far away.
            if (d >= 200.0f) GIANT_CHECK(cut.size() * 20 < all.size());
            // (And already at 100 m, where a wood's cost is: under a hundredth of them, 1,054 and
            // 1,208 of some 180,000 and 200,000. At the errors of before 2026-12-23 it was a fiftieth; 1,640 and 1,138 since 2027-01-01.)
            if (d >= 100.0f) GIANT_CHECK(cut.size() * 100 < all.size());
        }
    }
}

GIANT_TEST("tree: a far crown's clusters are full") {
    // A pack's maple as its far mesh comes: leaves of eleven triangles, each triangle with three
    // corners of its own. (The owner's wood of Fab maples drew clusters of twelve triangles each until
    // 2027-01-01; this crown's held 11 from 130 m on.)
    const float ppu = 1870.0f; // 2160 pixels high, 60 degrees
    TriangleMesh crown;
    u32 dice = 12345;
    const auto roll = [&] {
        dice = dice * 1664525u + 1013904223u;
        return static_cast<float>(dice >> 8) / static_cast<float>(1u << 24) * 2.0f - 1.0f;
    };
    const u32 blades = 4800;
    for (u32 leaf = 0; leaf < blades;) {
        const Vec3 at{roll() * 4.0f, roll() * 5.0f, roll() * 4.0f};
        if (length(at) > 5.0f) continue;
        ++leaf;
        const float lean = roll();
        std::array<Vertex, 13> rim{};
        for (usize i = 0; i < rim.size(); ++i) {
            const float turn = static_cast<float>(i) * 6.2832f / 13.0f, out = i % 2 == 0 ? 0.11f : 0.08f;
            rim[i].position = at + Vec3{std::cos(turn) * out, std::cos(turn) * out * lean, std::sin(turn) * out};
            rim[i].normal = Vec3{-lean, 1.0f, 0.0f} / std::sqrt(1.0f + lean * lean);
        }
        for (usize i = 1; i + 1 < rim.size(); ++i) {
            for (const usize corner : {usize{0}, i, i + 1}) {
                crown.indices.push_back(static_cast<u32>(crown.vertices.size()));
                crown.vertices.push_back(rim[corner]);
            }
        }
    }
    const ClusterMesh mesh = build_piece_clusters(crown, 11);
    u32 finest = 0, finest_clusters = 0;
    for (const Cluster& c : mesh.clusters) {
        GIANT_CHECK(c.triangle_count >= 1 && c.triangle_count <= k_cluster_max_triangles && c.vertex_count <= k_cluster_max_vertices);
        if (mesh.groups[c.group].depth == 0) {
            finest += c.triangle_count;
            ++finest_clusters;
            GIANT_CHECK(c.refined == -1 && c.triangle_count % 11 == 0); // (whole leaves)
        } else {
            GIANT_CHECK(c.refined >= 0 && mesh.groups[static_cast<usize>(c.refined)].depth + 1 == mesh.groups[c.group].depth);
        }
    }
    GIANT_CHECK(finest == 11 * blades);
    GIANT_CHECK(finest_clusters == (blades + 8) / 9); // (nine leaves of 13 corners fill a cluster: all full but the last)
    for (const auto& [d, most] : {std::pair{60.0f, 45000u}, std::pair{90.0f, 16000u}, std::pair{130.0f, 9000u}, std::pair{170.0f, 3000u}}) {
        LodView view;
        view.position = {0.0f, 0.0f, d};
        view.pixels_per_unit = ppu;
        std::vector<u32> chosen;
        select_clusters(mesh, view, chosen);
        usize triangles = 0;
        for (const u32 c : chosen) triangles += mesh.clusters[c].triangle_count;
        std::printf("crown at %.0f m: %zu clusters of %.1f triangles (%zu)\n", static_cast<double>(d), chosen.size(),
                    static_cast<double>(triangles) / static_cast<double>(chosen.size()), triangles);
        GIANT_CHECK(triangles > 30 * chosen.size() && triangles < most);
    }
    // The same leaves give the same clusters.
    const ClusterMesh again = build_piece_clusters(crown, 11);
    GIANT_CHECK(again.indices == mesh.indices && again.clusters.size() == mesh.clusters.size());
}
