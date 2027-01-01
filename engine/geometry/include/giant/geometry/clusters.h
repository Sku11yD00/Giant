// Cluster LOD: the virtual-geometry form of a mesh (the Nanite method).
//
// On import a mesh is cut into clusters of up to 128 triangles. Clusters are
// grouped, each group is simplified to about half its triangles with its
// outer border locked, and the result is cut into new clusters, level after
// level, until one group is left. That gives a DAG: coarse clusters cover the
// same surface as the finer ones they came from. Each frame a "cut" through
// it is chosen so every cluster's simplification error is under about one
// pixel; because group borders are locked, neighbouring clusters from
// different levels still meet without cracks.
//
// Built with meshoptimizer and its clusterlod.h (third_party/README.md).
// Everything is in mesh space; LodView carries the instance transform.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <algorithm>
#include <array>
#include <span>
#include <vector>

namespace giant::geometry {

inline constexpr u32 k_cluster_max_triangles = 128;
inline constexpr u32 k_cluster_max_vertices = 128;

struct Sphere {
    Vec3 center{};
    float radius = 0.0f;
};

// A sphere with the simplification error (metres) of the geometry it
// bounds. k_terminal_error marks the coarsest clusters: never replaced.
struct LodBounds {
    Vec3 center{};
    float radius = 0.0f;
    float error = 0.0f;
};
inline constexpr float k_terminal_error = 3.402823466e+38f; // FLT_MAX

struct Cluster {
    u32 first_index = 0;    // into ClusterMesh::indices
    u32 triangle_count = 0; // 1 to k_cluster_max_triangles
    u32 vertex_count = 0;   // distinct vertices, at most k_cluster_max_vertices
    u32 group = 0;          // the group it belongs to
    i32 refined = -1;       // the group it was simplified from; -1 for original triangles
    Sphere bounds;          // tight, for culling
};

// Clusters of one group are contiguous. `simplified` is the error and
// bounds of the group's simplified replacement (its clusters are drawn
// while that replacement would be too coarse).
struct ClusterGroup {
    u32 depth = 0; // 0 holds the original triangles
    u32 first_cluster = 0;
    u32 cluster_count = 0;
    LodBounds simplified;
};

// Spatial tree over the groups, for fast cuts: one tree per depth (nodes
// 0 to levels - 1 are the roots). A node's bounds cover the worst error of
// every group below it, so a node that is precise enough is skipped whole.
struct ClusterNode {
    LodBounds bounds;
    i32 group = -1; // leaf: the group; internal: -1
    u32 child_offset = 0;
    u32 child_count = 0;
};

inline constexpr u32 k_paint_in_words = 1; // ClusterMesh::paint
struct ClusterMesh {
    std::vector<Vertex> vertices; // shared by every level
    // The way each vertex grows where it is drawn thinner than a pixel
    // (mesh.h's pack_grow), one per vertex; empty: none grow (the ground).
    // A skinned mesh's vertices never grow (their normals turn with the
    // pose): theirs hold how skin relief may move them (mesh.h's
    // k_relief_vertex and its pins) and the colour painted on it (pack_paint).
    std::vector<u32> grow;
    // One colour painted over the whole of a mesh without bones (pack_paint; 0: white): a figure baked
    // in a pose keeps the average of what was painted on its vertices. Or k_paint_in_words: each vertex's
    // own, in its grow word, which then says nothing of growing (paint_vertices).
    u32 paint = 0;
    std::vector<u32> indices;     // per cluster, into vertices
    std::vector<Cluster> clusters;
    std::vector<ClusterGroup> groups; // in increasing depth
    std::vector<ClusterNode> nodes;
    u32 levels = 0;
    Sphere bounds; // the whole mesh
    u32 source_triangles = 0;

    bool empty() const { return clusters.empty(); }
};

// Builds the hierarchy. Indices must be in range (asserted); degenerate
// triangles and duplicate vertices are fine. An empty mesh gives an empty
// result. Single-threaded: a few seconds per million triangles in release.
// Vertices marked k_vertex_locked in `locked` (one per mesh vertex, or empty)
// keep their place at every level: the edges of terrain tiles, which must
// meet their neighbours' at any detail. Vertices marked k_vertex_seam may go,
// but keep the seam they are on (two vertices at one place with other
// normals or uvs) whole: they only slide along it, with their twins (a
// terrain tile's edge and its wall, which fold along it).
// `growing`: whether ClusterMesh::grow is made, and the vertices that count
// with the mesh's own (grow_directions' `with`).
// Moves on with any change that gives the same triangles another hierarchy (build_clusters,
// build_piece_clusters, the simplifier, the grow directions): hierarchies kept on disk are named
// by it, and one built by an older way is built again.
inline constexpr u32 k_cluster_build_version = 2;
// Puts the colours painted on `vertices` (rgba, one each) on `mesh`, built from them without bones (a
// character's hair as it stands with nothing to play): each vertex's in its grow word, so it no longer
// grows where it is thin, as the same hair posed does not. Vertices that were not among them are white.
void paint_vertices(ClusterMesh& mesh, std::span<const Vertex> vertices, std::span<const u32> colors);
inline constexpr u8 k_vertex_locked = 1;
inline constexpr u8 k_vertex_seam = 2;
struct Growing {
    bool on = true;
    std::span<const Vertex> with{};
};
ClusterMesh build_clusters(const TriangleMesh& mesh, std::span<const u8> locked = {}, const Growing& growing = {});

// Several hierarchies as one mesh: the parts' vertices, clusters and groups one after another
// (groups in increasing depth again), one tree over them all. For a big mesh cut into parts that
// were built at the same time on several threads (build_clusters is single-threaded): where the
// parts meet their shared vertices must have been locked, so the parts fit at every detail.
// Parts' `grow` are kept only if every part has them.
ClusterMesh merge_clusters(std::vector<ClusterMesh> parts);

// Leaves: a mesh of many small separate pieces, each `piece_triangles`
// triangles in a row of `mesh.indices` (make_tree's leaves). Simplifying
// such a mesh as a surface finds nothing to collapse, and its far levels
// either keep every piece or lose them all, so a far crown goes bald.
// Here each coarser level instead merges the pieces two by two, nearest
// together: one piece at the pair's middle (weighted by area), shaped as
// the larger, scaled to the area of both, so the crown keeps about the
// cover it had, in half as many triangles. Its error is how far the
// original pieces' middles moved plus how much it grew. Clusters hold up
// to k_cluster_max_triangles triangles of whole pieces (a merged piece keeps only its largest triangles); no vertex grows
// (`grow` is empty: a flat leaf has no outside to grow towards).
ClusterMesh build_piece_clusters(const TriangleMesh& mesh, u32 piece_triangles);

// The error a merged piece counts (build_piece_clusters and simplify_part, assembly.h).
// How large (radius, in pixels) a merged piece may be drawn: eight times over. (0.4 and half the
// move drew a wood's edge with 70 million triangles at 4K; at half of each it is 20 million and
// the crowns looked the same at 40, 100 and 250 m: the owner's machine, 2026-12-08. At 0.12 with
// the move at 0.08 a Fab maple's crown has half the triangles again at 60 and 100 m and hides 90
// in 100 of the whole crown's pixels where it hid 94: measured, 2026-12-23.)
inline constexpr float k_piece_error_per_radius = 0.12f;
// The fewest pieces a mesh of pieces is merged down to (its coarsest level).
inline constexpr usize k_piece_fewest = 4;
// The fewest triangles a merged piece is thinned to (pieces of fewer keep theirs).
inline constexpr usize k_piece_fewest_triangles = 2;
// How many times the usual distance (the median) between a pair of pieces is too far to merge it.
// (Two: at three a far mesh of a pack's leaves drew half the triangles again from 60 to 130 m, one
// pair holding each group back; at one and a half so few merge that most crowns draw more.)
inline constexpr float k_piece_too_far = 2.0f;
// And how much of the way its originals' middles moved counts: a leaf may stand twelve pixels from
// where the two it stands for were, about its own size there. (At a quarter, a Fab maple's far
// crown of 15,000 leaves stayed at its second level out to 100 m, 69,000 triangles for a crown
// 130 pixels wide, the moves and not the size holding every level back: 2026-12-23.)
inline constexpr float k_piece_error_per_move = 0.08f;
// A merged piece's own error: by its size, and by how far its originals' middles moved.
inline float piece_error(float radius, float moved) {
    return std::max(k_piece_error_per_radius * radius, k_piece_error_per_move * moved);
}
// The same for an assembly's far mesh (simplify_part, assembly.h), which counts more of both: its
// merged leaves are its finest, and a wood with more plants than there is room to draw part by
// part shows far meshes ten metres from the eye. (At the errors above a far leaf of 0.4 m stood
// 0.6 m from its originals and passed as five centimetres.)
inline constexpr float k_far_piece_error_per_radius = 0.2f;
inline constexpr float k_far_piece_error_per_move = 0.12f;
inline float far_piece_error(float radius, float moved) {
    return std::max(k_far_piece_error_per_radius * radius, k_far_piece_error_per_move * moved);
}
// The share of a pair's area the merged piece takes: spread out, fewer, larger pieces overlap
// less than the many they stand for, so the whole of both would cover more of the screen. (The
// whole of it thickened the engine's own broadleaf to twice its cover at 350 m: 2026-12-23.)
inline constexpr float k_piece_area_kept = 0.95f;

// A skinned mesh's clusters, vertices merged only where their weights
// and morph deltas match too. `weights` is one per ClusterMesh vertex;
// `morphs` are the mesh's targets, in its order, their deltas renumbered to
// ClusterMesh vertices (every level's: they index the one array). Empty
// when the mesh is, or it has not one weight per vertex. Morph deltas must
// name vertices in range, in increasing order (asserted).
//
// Without `levels`: its original triangles alone, one level, every group
// terminal (simplification errors measured at bind need a renderer that
// allows for the pose). With `levels`: the whole hierarchy as
// build_clusters makes it, errors and bounds in bind space; simplification
// only drops vertices, so every level's vertices keep their own weights
// and deltas, and weight and morph seams (corners at one place with other
// weights or deltas: lips that part) are kept at every level, so no coarse
// triangle takes a corner from across one. Errors are measured on the base
// shape: a renderer allows for how far its morphs move it.
// `locked` is build_clusters' (one per mesh vertex, or empty; with `levels`).
// The renderer can leave a depth unposed where none of it is drawn: that
// is where its tree's root (nodes[depth]: every group of the depth, its
// worst error) projects under the cut's threshold, the cut's own rule for
// skipping it whole (whatever is loaded: a group not loaded only makes
// coarser clusters draw). That holds while the cut uses these bind-space
// bounds: a renderer widening or refitting them for the pose must treat
// the roots the same way.
// Every vertex's grow word holds its relief pins (mesh.h's k_relief_*):
// seams and open borders found by place over the original triangles; and the
// colour painted on it, where the mesh has any (mesh.h's pack_paint).
struct SkinnedClusterMesh {
    ClusterMesh mesh;
    std::vector<SkinWeights> weights;
    std::vector<MorphTarget> morphs;
};
SkinnedClusterMesh build_skinned_clusters(const SkinnedTriangleMesh& mesh, bool levels = false,
                                         std::span<const u8> locked = {});

// Planes (xyz normal pointing inside, w offset) in camera-relative space.
struct Frustum {
    std::array<Vec4, 5> planes{}; // left, right, bottom, top, near (no far plane)
};
// From a reverse-Z, infinite-far view-projection matrix (Renderer).
Frustum frustum_from_view_projection(const Mat4& view_projection);
bool sphere_in_frustum(const Frustum& frustum, const Vec3& center, float radius);

// How one instance of a mesh is seen.
struct LodView {
    // Mesh space to camera-relative space.
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    // An error of e metres at distance d covers e / d * pixels_per_unit
    // pixels: 0.5 * cot(vertical_fov / 2) * viewport height in pixels.
    float pixels_per_unit = 1000.0f;
    float near_plane = 0.1f;
    float threshold_pixels = 1.0f;
    const Frustum* frustum = nullptr; // null: no culling
    // How far (mesh units) any vertex may sit from where the LOD spheres
    // have it: a skinned mesh's pose, its spheres at bind. Every sphere
    // widens by it (the same for all keeps the cut whole).
    float pose_reach = 0.0f;
};

// The error of `bounds` on screen, in pixels; larger for coarser geometry
// (which the cut relies on). Non-uniform scale uses the largest axis.
float projected_error(const LodBounds& bounds, const LodView& view);

// Streaming: which groups' geometry is loaded. A group that is not loaded
// counts as precise enough, so the coarser clusters made from it are drawn
// instead; the cut stays whole as long as every loaded group's parents are
// loaded too (GroupLinks), which holds from the terminal groups down.
struct LodResidency {
    const std::vector<u8>* resident = nullptr; // per group: nonzero when loaded
    std::vector<u32>* wanted = nullptr;        // appends groups needed but not loaded
    std::vector<u32>* used = nullptr;          // appends loaded groups the cut reached
};

// Appends the clusters of the cut for `view` (indices into mesh.clusters),
// skipping clusters outside the frustum. Every part of the surface is
// covered by exactly one chosen cluster.
void select_clusters(const ClusterMesh& mesh, const LodView& view, std::vector<u32>& out,
                     const LodResidency* residency = nullptr);

// A group's parents are the coarser groups holding clusters simplified from
// it; its children the finer groups its clusters were simplified from.
// Terminal groups (no replacement) have no parents: they are the roots.
struct GroupLinks {
    std::vector<u32> parent_offsets; // groups + 1 entries: parents of g are
    std::vector<u32> parents;        // parents[parent_offsets[g] .. parent_offsets[g + 1])
    std::vector<u32> child_offsets;
    std::vector<u32> children;

    std::span<const u32> parents_of(u32 group) const {
        return {parents.data() + parent_offsets[group], parent_offsets[group + 1] - parent_offsets[group]};
    }
    std::span<const u32> children_of(u32 group) const {
        return {children.data() + child_offsets[group], child_offsets[group + 1] - child_offsets[group]};
    }
};
GroupLinks link_groups(const ClusterMesh& mesh);
inline bool is_root_group(const ClusterGroup& group) { return group.simplified.error >= k_terminal_error; }

} // namespace giant::geometry
