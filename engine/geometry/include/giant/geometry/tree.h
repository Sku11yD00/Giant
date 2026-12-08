// Trees made from rules: a trunk, its limbs, branches and twigs as tapering
// tubes, and every leaf as a few triangles of its own (no cards: nothing
// cut out by a texture's alpha, which shimmers without temporal
// anti-aliasing). Some 200,000 triangles a tree; build_piece_clusters gives
// the leaves' distant levels (they merge into fewer, larger ones) and
// build_clusters the wood's.
//
// Metres, +Y up, the trunk's foot at the origin (a little under it, so it
// stands in sloping ground). The same kind and seed always give the same
// tree from one build, and are meant to on every machine: no library random
// numbers, one draw a statement, no platform maths beyond IEEE float
// sin/cos/sqrt, whose last bit may differ between compilers (positions then
// agree to a micrometre; a count worked out from such a float could in
// principle fall the other way on another compiler, and the tree past it
// differ: nothing saved depends on its triangles).
#pragma once

#include "giant/core/types.h"
#include "giant/geometry/mesh.h"

#include <optional>
#include <string_view>

namespace giant::geometry {

// broadleaf: an oak-like crown on a trunk that splits into limbs, about
// 12 m. conifer: a spruce-like cone of drooping branches round a trunk to
// the top, about 16 m.
enum class TreeKind { broadleaf, conifer };
const char* to_string(TreeKind kind);
std::optional<TreeKind> tree_kind_from_string(std::string_view name);

struct TreeMeshes {
    TriangleMesh wood;   // the trunk and every branch, uvs along the bark (1 m an image)
    TriangleMesh leaves; // each leaf two-sided in use (one face: draw it two-sided), uvs across the leaf
    float height = 0.0f; // the top, metres
    float crown_radius = 0.0f; // the furthest any of it reaches from the trunk's axis
    u32 leaf_count = 0;
    u32 leaf_triangles = 4; // each leaf's, in a row (build_piece_clusters' piece_triangles)
};

TreeMeshes make_tree(TreeKind kind, u32 seed);

} // namespace giant::geometry
