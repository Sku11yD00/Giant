// Pre-cut breakable files (destruction plan, step 1): a building, wall or
// prop cut ahead of time into pieces, in levels, the way The Finals' are
// (cut in Blender or another tool; the guide is docs/breakable-files.md).
// One glTF (.glb or .gltf) is one breakable thing:
//
//   <root>           an empty (any name) whose extras say "giant_breakable": 1
//     <x>_whole      optional: the thing uncut, drawn while nothing is loose
//     L1_<x>         the big pieces (panels, slabs, columns), the root's children
//       L2_<x>       pieces cut from the L1 piece they are the children of
//         L3_<x>     ... and so on to L4_ (shards, splinters)
//       <x>_col      optional, under any piece: its collision (a convex mesh)
//
// Extras (Blender's custom properties, exported with "Custom Properties"):
// "giant_material" (concrete, brick, stone, wood, plaster, drywall, glass,
// metal; a piece without one takes its parent's), "giant_strength" (N s),
// "giant_support" and "giant_anchor" (1). A material named "Inside..." is
// what the cut faces show.
//
// What cannot be placed in the levels (a piece named L3_ under an L1_, an
// object with no mesh, too many pieces) is left out and said in `problems`,
// one line each naming the object, so a mistake is named, never silently
// broken.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/gltf.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace giant::geometry {

inline constexpr u32 k_max_breakable_pieces = 2000;    // all levels of one file
inline constexpr u32 k_max_breakable_children = 64;    // pieces cut from one piece
inline constexpr u32 k_max_breakable_level = 4;
inline constexpr usize k_max_breakable_hull = 64;      // collision hull points kept a piece
inline constexpr u64 k_breakable_piece_triangles = 2000; // more is said (kept)
inline constexpr float k_smallest_breakable_piece = 0.05f; // metres across; smaller is said (kept)
inline constexpr u32 k_breakable_no_parent = ~0u;

struct BreakablePiece {
    std::string name;                   // the object's name (unique in the file)
    u32 parent = k_breakable_no_parent; // its index in BreakableFile::pieces (earlier)
    u32 level = 0;                      // 1 to 4 (the whole: 0)
    bool whole = false;
    // Where it stands relative to the root (scale, then rotation, then position).
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    // Its collision hull's corners in its own frame (before `scale`): its _col's if it has one,
    // else its mesh's own. Empty for the whole.
    std::vector<Vec3> hull;
    Vec3 lo{}; // its mesh's bounds, in its own frame
    Vec3 hi{};
    std::string material; // "giant_material", its parent's when not its own ("": not said)
    float strength = 0.0f;
    bool support = false;
    bool anchor = false;
    u64 triangles = 0;
    bool inside_faces = false; // some of its triangles use an "Inside..." material
};

struct BreakableFile {
    std::string root;                  // the root object's name
    std::vector<BreakablePiece> pieces; // the whole first (if any), then each piece before its children
    std::vector<std::string> problems; // one line each: what was left out or is off, and why
    std::string error;                 // not a breakable file, or not readable
    bool ok() const { return error.empty(); }
};

// Whether a glTF's scene has an object whose extras say "giant_breakable" (cheap: no buffers).
bool is_breakable_gltf(const std::filesystem::path& path);
// Reads a pre-cut file's pieces, levels and extras (and each piece's hull from its points).
BreakableFile read_breakable_gltf(const std::filesystem::path& path);
BreakableFile read_breakable_gltf_memory(std::span<const u8> data);
// One object's mesh alone, in its own frame (not the file's): a pre-cut piece as drawn.
ImportResult import_gltf_node(const std::filesystem::path& path, std::string_view node_name);
ImportResult import_gltf_node_memory(std::span<const u8> data, std::string_view node_name);
// Many objects of one file, the file read and parsed once (a pre-cut file's pieces at import):
// each as import_gltf_node's, in the order named.
std::vector<ImportResult> import_gltf_nodes(const std::filesystem::path& path, std::span<const std::string> names);
// At most `most` of `points` that span their convex hull: those farthest along evenly spread
// directions (each once), the hull's corners kept where it has few.
std::vector<Vec3> hull_points(std::span<const Vec3> points, usize most = k_max_breakable_hull);

} // namespace giant::geometry
