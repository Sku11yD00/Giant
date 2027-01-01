// Triangle meshes as plain data, and the built-in shapes. Front faces wind
// counter-clockwise seen from outside (the rhi's convention). Metres, +Y up.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace giant::geometry {

// A texture coordinate: (0, 0) is the image's top-left corner, v runs down
// (glTF's and D3D's convention). Repeats past 0..1.
struct TexCoord {
    float u = 0.0f;
    float v = 0.0f;
    constexpr bool operator==(const TexCoord&) const = default;
};

// The tangent frame maps a normal map onto the surface, as glTF defines it:
// `tangent` points along +u, the bitangent is bitangent_sign *
// cross(normal, tangent) and points up the image (toward smaller v), so
// green-up normal maps read right. Meaningful once generate_tangents (or a
// file) set it; the GPU form keeps it perpendicular to the normal whatever
// it holds.
struct Vertex {
    Vec3 position;
    Vec3 normal; // unit
    TexCoord uv{};
    Vec3 tangent{1.0f, 0.0f, 0.0f}; // unit
    float bitangent_sign = 1.0f;    // +1 or -1 (mirrored texture mapping)
};
static_assert(sizeof(Vertex) == 48, "the simplifier reads the normal and uv as 5 floats in a row");

// A vertex as the GPU reads it (k_packed_vertex_bytes, the geometry pool's
// layout, engine/render/shaders/common.slang): the position as floats, the
// normal and tangent as octahedral snorm16 pairs (the tangent's lowest y bit
// holding the bitangent sign: 1 for -1), the uv as floats, then the way it
// grows (pack_grow; 0: it does not).
struct PackedVertex {
    float position[3];
    u32 normal;
    u32 tangent;
    float uv[2];
    u32 grow;
};
inline constexpr u32 k_packed_vertex_bytes = 32;
static_assert(sizeof(PackedVertex) == k_packed_vertex_bytes);

// A unit vector as two snorm16 octahedral coordinates (x low, y high);
// about 0.003 degrees apart. Zero or non-finite vectors pack as +Z.
u32 pack_octahedral(const Vec3& unit);
Vec3 unpack_octahedral(u32 packed);
// The tangent is first made perpendicular to the normal (any perpendicular
// when it is parallel or zero); a non-unit normal is normalised (+Y if zero).
// `grow`: the way it grows (pack_grow), 0 for none.
PackedVertex pack_vertex(const Vertex& vertex, u32 grow = 0);

// Growing. Something thinner than a pixel (a far trunk, a railing, a mast)
// lands on a pixel in one frame and between two in the next, so it blinks
// as the camera moves. The renderer therefore draws every vertex half a
// pixel further out (half a texel in a shadow map), so the thinnest thing
// is a pixel wide and never drops out. The way a vertex
// grows is worked out once per mesh from every vertex at its place: the
// direction midway between their normals, and as far along it as moves
// each of their faces out by one (a cube's corner: along its diagonal, by
// the square root of three), at most k_most_grow. Vertices at one place get
// one answer, so faces meeting at a hard edge stay joined, at every level
// of detail. Normals that cancel (the two faces of a leaf card) do not grow.
//
// Packed in 32 bits: the direction as two snorm12 octahedral coordinates
// (x in bits 0 to 11, y in 12 to 23), the length in 64ths in bits 24 to 31
// (0: none).
inline constexpr float k_most_grow = 2.0f;
u32 pack_grow(const Vec3& grow);
Vec3 unpack_grow(u32 packed);
// One per vertex. Vertices at the same place (bit for bit) share one.
// `with`: more vertices whose normals count at their places (the rest of a
// mesh drawn in parts: a corner where two parts meet must grow one way in
// both); none is returned for them.
std::vector<u32> grow_directions(std::span<const Vertex> vertices, std::span<const Vertex> with = {});

// Skin relief (the renderer's subdivision and displacement near the camera,
// architecture.md "Skin relief"). A skinned mesh's vertices never grow (their
// normals turn with the pose), so their grow word (length 0) says instead
// how relief may move them: k_relief_vertex marks one of a skinned mesh;
// k_relief_fixed, it is not displaced (a seam: another vertex at its place
// has other uvs, normal, weights or morphs, so a displacement map read
// either side could part them; or the mesh's open border, where another
// part with its own map meets it); k_relief_flat, it is not rounded either
// (its normal, weights or morphs differ there, or the border). A word with
// no k_relief_vertex (every other mesh's) is never refined.
inline constexpr u32 k_relief_vertex = 1;
inline constexpr u32 k_relief_fixed = 2;
inline constexpr u32 k_relief_flat = 4;
// The colour painted on a skinned mesh's vertex (SkinnedTriangleMesh::colors), in the bits its relief
// word leaves free: 3 to 23, seven bits each of red, green and blue, how far each lies under white, so
// a word without one is white and the vertices of a mesh nobody painted are as they were. As painted:
// what it means is the material's (a hair card's, how far to its other colour). The alpha is not in it.
inline constexpr u32 k_paint_shift = 3;
u32 pack_paint(u32 rgba);
u32 unpack_paint(u32 word); // rgba, its alpha 255
inline constexpr u32 k_no_paint = 0xFFFFFFFFu; // white
// A road's vertices do not grow either: their word (length 0, no relief) says how far the road's
// edge lies from its middle there (`half`, metres, to a centimetre, at most 81) and how near each of
// its edges (`left`, its uv's u under 0, and `right`) is to another road, 0 to 1 in fifteenths: 1 on
// one (its gutters and wheel tracks end there, and on that side its picture's lines and verges),
// less the further off (its picture's tone evens out toward a crossing). Read by resolve.slang; 0:
// not told.
u32 pack_laid(float half, float left, float right);
inline u32 pack_laid(float half, bool joined) { return pack_laid(half, joined ? 1.0f : 0.0f, joined ? 1.0f : 0.0f); }
Vertex unpack_vertex(const PackedVertex& packed);

struct TriangleMesh {
    std::vector<Vertex> vertices;
    std::vector<u32> indices; // triangles
};

// Which joints move a vertex, and how much (in 255ths, summing to 255;
// unused slots weigh 0).
struct SkinWeights {
    std::array<u16, 4> joints{};
    std::array<u8, 4> weights{};
    bool operator==(const SkinWeights&) const = default;
};

// One vertex's move under a morph target (blend shape) at full weight:
// added to its position, and to its normal (renormalised after).
struct MorphDelta {
    u32 vertex = 0;
    Vec3 position{};
    Vec3 normal{};
};

// A morph target: the vertices it moves (sparse, in increasing vertex
// order, each once), its name (unique in its mesh) and the weight the mesh
// rests at (glTF's default weights).
struct MorphTarget {
    std::string name;
    float weight = 0.0f;
    std::vector<MorphDelta> deltas;
};
inline constexpr u32 k_max_morph_targets = 2048;    // per mesh (a Character Creator face has near 500, and
                                                    // grafts, soft parts and swells add theirs)
inline constexpr usize k_max_morph_name_bytes = 128; // UTF-8

// A mesh in its bind space (giant/anim/skeleton.h), one weight per vertex,
// and its morph targets (deltas in bind space, applied before skinning).
struct SkinnedTriangleMesh {
    TriangleMesh mesh;
    std::vector<SkinWeights> weights;
    std::vector<MorphTarget> morphs;
    // The colours painted on its vertices, as the file has them (rgba, red lowest), one per vertex;
    // empty: none, or all of them white.
    std::vector<u32> colors{};
};

// The triangles of `mesh` whose entry in `triangle_parts` (one per
// triangle) is `part`, in their order, with the vertices they use (in the
// order first used). Empty when there are none, or when `triangle_parts`
// is not one per triangle.
TriangleMesh part_of(const TriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part);
// The same of a skinned mesh: its vertices' weights with them, and every
// morph target kept by name and rest weight (so the parts of one mesh take
// the same weights in the same order), each with the moves of the vertices
// this part kept.
SkinnedTriangleMesh part_of(const SkinnedTriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part);
// Where a part meets the others: one flag per vertex of part_of's mesh (in
// its order), non-zero where another part has a corner at the same place.
// Given to build_clusters as its locked vertices, the parts keep those
// corners at every level of detail, so they meet without cracks however
// coarse each is drawn. Empty when `triangle_parts` is not one per triangle.
std::vector<u8> part_seams(const TriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part);
// The same in two steps, for many parts of one big mesh (the first is the
// slow one): the flags of every vertex of the mesh, once, then a part's.
std::vector<u8> seam_vertices(const TriangleMesh& mesh, std::span<const u16> triangle_parts);
std::vector<u8> part_seams(const TriangleMesh& mesh, std::span<const u16> triangle_parts, u16 part,
                           std::span<const u8> seam_vertices_of_mesh);

TriangleMesh make_cube();                                      // 1 m, centred, flat faces
TriangleMesh make_sphere(u32 segments = 48, u32 rings = 24);   // 1 m wide, centred
TriangleMesh make_plane();                                     // 1 m square, y = 0, facing +Y

// Area-weighted smooth normals from the triangles (for meshes without any).
// Vertices no triangle uses get +Y.
void compute_normals(TriangleMesh& mesh);

// Tangents from the uvs, the MikkTSpace way: each triangle's +u and +v
// directions, weighted by the corner's angle, summed per vertex (vertices
// alike in position, normal and uv summed together; triangles without area
// left out) and made
// perpendicular to its normal; the bitangent sign says whether +v follows
// cross(normal, tangent). A vertex whose triangles disagree on that sign (a
// mirrored uv seam) is split in two, the copy appended (with its weights,
// when `weights` holds one per vertex). Where the uvs give no direction
// (none, or degenerate) the tangent is any perpendicular of the normal.
// Vertices marked non-zero in `keep` (one per vertex, or empty) keep the
// tangent they have (a file's own) and are never split. `split_from`, when
// given, gets the vertex each appended copy was split from, in order.
void generate_tangents(TriangleMesh& mesh, std::vector<SkinWeights>* weights = nullptr,
                       std::span<const u8> keep = {}, std::vector<u32>* split_from = nullptr);

} // namespace giant::geometry
