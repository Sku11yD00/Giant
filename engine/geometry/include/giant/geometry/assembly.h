// Assemblies (foliage assembly plan, piece 1; as Unreal's Nanite
// assemblies): a plant made of a few part meshes placed many times each, a
// trunk once, a branch a hundred times, a spray of leaves two thousand, so
// it stores each part's triangles once and a list of placements (a
// transform each), not millions of triangles.
//
// Near the camera the renderer draws the parts themselves, each placement
// an instance of its part mesh (Renderer::set_assembly); farther off it
// draws one merged mesh made here (assembly_far_mesh): every placement of
// every part simplified to `far_error` metres and joined, which then has
// its own cluster levels as any mesh does, and past those the voxel world
// stands in. The renderer swaps parts for the merged mesh only where its
// error is under the frame's pixel threshold, so the swap does not show.
//
// An assembly draws with one material: a plant with wood and leaves is two
// (as make_tree's are two meshes): read_assembly_file groups a file's parts
// by the material each names.
//
// The file (`.assembly`, text, rule 8), a line each, `#` starting a comment:
//
//   assembly 1
//   far_error 0.05                      (optional: metres, default k_default_far_error)
//   part <name> <mesh file> [material]  (material: a name, "" when left out; files beside this one.
//                                        A mesh file with a material of that name gives the part
//                                        only that material's triangles, so a branch file of twig
//                                        and leaves is named by two parts, one of each)
//   place <part name> <x y z> <qx qy qz qw> <sx sy sz>
//
// The Unreal exporter (tools/unreal/export_meshes.py) writes it from a
// Nanite assembly's parts and their transforms.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/geometry/tree.h"

#include <string>
#include <string_view>
#include <functional>
#include <span>
#include <vector>

namespace giant::geometry {

inline constexpr float k_default_far_error = 0.05f; // metres: swapped for parts about 90 m off at 4K
inline constexpr u32 k_max_assembly_placements = 1u << 16; // as Unreal's (65k part instances)
inline constexpr u32 k_max_assembly_parts = 256;

// One placement of a part: its transform in the assembly's space (scale, then rotation, then position).
struct AssemblyPlacement {
    u32 part = 0;
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    bool operator==(const AssemblyPlacement&) const = default;
};

struct Assembly {
    std::vector<TriangleMesh> parts;
    // Per part, the triangles in a row that make one leaf when the part is made of separate leaves
    // (simplified as such: merged two by two, never collapsed); 0: a surface.
    std::vector<u32> leaf_triangles;
    std::vector<AssemblyPlacement> placements;
    float far_error = k_default_far_error;
    // Per part (or none), one a vertex: not zero where the part's vertex stays where it is at every
    // detail (a chopped trunk's cut edge, which the notch's band meets: the owner's machine,
    // 2026-12-23, showed a pale line round a notched Fab maple, the far trunk's cut edge having
    // moved by up to the far error).
    std::vector<std::vector<u8>> locked;
};

// A vertex moved by a placement: its position, normal and tangent (the normal by the inverse
// transpose, so a squashed part keeps true normals; a mirroring scale flips the winding, which
// place_part undoes).
Vertex place_vertex(const Vertex& v, const AssemblyPlacement& at);
// A part's triangles where a placement puts them, appended to `out` (the winding kept outward under
// a mirroring scale).
void place_part(const TriangleMesh& part, const AssemblyPlacement& at, TriangleMesh& out);

// A part simplified until its error would pass `error` metres (meshoptimizer, borders free: a part
// is drawn whole far off; with `leaf_triangles`, leaves merged two by two nearest first as
// build_piece_clusters' levels are, so a far crown keeps its cover). Never empty for a non-empty part.
// `locked`: one a vertex or none, not zero where the vertex stays in place (a surface only).
TriangleMesh simplify_part(const TriangleMesh& part, float error, u32 leaf_triangles = 0, std::span<const u8> locked = {});

// A pack's leaves as pieces: a part of many small separate leaves (found as its triangles joined
// at corners in one place) has its triangles put in rows, one leaf after another, and the count a
// leaf is returned, for Assembly::leaf_triangles. A leaf's small loose bits (a stalk of one triangle
// beside a blade of ten) go with the blade nearest. 0, the part untouched: not such a part (leaves
// of unlike counts, one joined surface, or leaves over `most` triangles each).
u32 leaf_pieces(TriangleMesh& part, u32 most = 32);

// The merged far mesh: each part simplified once (simplify_part, at the assembly's far_error), then
// every placement of it joined. `triangles_kept`, when given, gets each part's simplified count.
// `simplify`, when given, stands in for simplify_part (the editor's, which keeps big parts' on disk).
using PartSimplifier = std::function<TriangleMesh(const TriangleMesh& part, float error, u32 leaf_triangles, std::span<const u8> locked)>;
TriangleMesh assembly_far_mesh(const Assembly& assembly, std::vector<u32>* triangles_kept = nullptr, const PartSimplifier& simplify = {});

// A sphere round every placement's part (each part's own bounds moved; the parts' meshes are not
// walked again per placement).
struct AssemblyBounds {
    Vec3 center{};
    float radius = 0.0f;
};
AssemblyBounds assembly_bounds(const Assembly& assembly);

// --- The file ---
struct AssemblyFilePart {
    std::string name;
    std::string mesh;     // a path beside the file
    std::string material; // "" when the line names none
    bool operator==(const AssemblyFilePart&) const = default;
};
struct AssemblyFile {
    std::vector<AssemblyFilePart> parts;
    std::vector<AssemblyPlacement> placements; // part: index into parts
    float far_error = k_default_far_error;
    bool operator==(const AssemblyFile&) const = default;
};
struct AssemblyFileResult {
    AssemblyFile file;
    std::string error; // "" when read; else what is wrong, with its line
};
AssemblyFileResult parse_assembly_file(std::string_view text);
std::string write_assembly_file(const AssemblyFile& file);

// The materials a file names, in the order first named ("" for parts naming none).
std::vector<std::string> assembly_materials(const AssemblyFile& file);

// --- A tree made as an assembly (geometry::make_tree's kinds): a trunk once, a branch part and
// a spray of leaves placed along the limbs, for tests, the sandbox and the stress probe ---
struct AssemblyTree {
    Assembly wood;   // the trunk (part 0, placed once) and the branch part
    Assembly leaves; // the leaf spray part (leaf_triangles: 4)
    float height = 0.0f;
    float trunk_radius = 0.0f; // at the foot
};
AssemblyTree make_assembly_tree(TreeKind kind, u32 seed);

} // namespace giant::geometry
