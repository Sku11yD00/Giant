// glTF 2.0 import (.gltf with its buffers, or .glb), through cgltf.
//
// The default scene (or every root node) is flattened into one triangle
// mesh in the file's own space: node transforms applied, mirrored nodes
// rewound, normals transformed (or made flat when the file has none, as the
// glTF spec asks). Units are metres and +Y is up, as in the engine.
//
// Read for now: positions, normals, texture coordinates (the set its material's colour map is on, that map's KHR_texture_transform worked in),
// tangents and indices of triangle, strip and fan primitives, the
// positions of line primitives (hair curves: ImportResult::curves), and one skin
// with its skeleton and animation clips. Tangents the file lacks are made
// from the uvs (generate_tangents, mesh.h).
// Materials are read as their metallic-roughness values and images
// (ImportedMaterial; the mesh itself is one, so a drawer picks one of
// them); morph targets are read for skinned files only (else skipped with a
// warning); compressed files (Draco, meshopt) are refused.
//
// Skinned files. When a mesh the scene shows is skinned, the file is read
// as one character: `mesh` is it in its rest pose (as if no clip played),
// and `skinned` the same triangles in bind space with each vertex's joints
// and weights (the four heaviest, of JOINTS_0/WEIGHTS_0 and _1), the
// skeleton and every animation's joint channels (and morph weights). Skinned meshes ignore
// their node's transform (glTF's rule); meshes that are not skinned but
// hang under a joint (a sword in a hand) move rigidly with it, and others
// with the first root joint. Nodes between two joints become joints too
// (unweighted), so their transforms and animation count. One skin only.
//
// Morph targets (blend shapes) of a skinned file's meshes, its rigid parts'
// too, go to `skinned->mesh.morphs`: each target's position and normal
// moves at full weight, in bind space, on the vertices it moves (glTF's
// NORMAL deltas; flat-shaded meshes take their faces' turn), named by the
// mesh's targetNames (else "<mesh name>#<index>", "mesh#<index>" for an
// unnamed mesh, so two unnamed meshes' targets merge too) and merged by
// name over the file's meshes, so one weight moves a face and its teeth (a
// name repeated within one mesh: the first stands); the rest weight is the
// first non-zero default weight a node (else its mesh) gives (a skinned
// mesh shown by several nodes is read once: its first node's). Names are
// cut to k_max_morph_name_bytes. At most k_max_morph_targets (a mesh with
// over four times that is refused); tangent deltas are not read (the posed
// tangent is made perpendicular to the posed normal). `mesh`, the rest
// pose, is of the base shape: no morph weight applied.
// Animated weights (a node's `weights` channel) become one Path::morph
// channel per target the import kept, pointing at its merged morph (a
// mesh's dropped target's weights are skipped; a mesh shown by two
// nodes has one set of morphs, so both nodes' channels move the same ones).
#pragma once

#include "giant/anim/skeleton.h"
#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/mesh.h"
#include "giant/geometry/soft_parts.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace giant::geometry {

// Larger files are refused rather than run out of memory.
inline constexpr u64 k_max_import_triangles = 16'000'000;
inline constexpr u64 k_max_import_vertices = 3 * k_max_import_triangles; // read, over all nodes
inline constexpr u64 k_max_import_file_bytes = u64{2} << 30; // 2 GiB, buffers included
// The values a glTF's morph targets may have read (about three a vertex of
// each part a target touches): grown with k_max_morph_targets (4x since 512).
inline constexpr u64 k_max_gltf_morph_values = 4 * k_max_import_vertices;
inline constexpr u64 k_max_import_curves = 262144;          // hair curves kept (the first)
inline constexpr u64 k_max_import_curve_points = 16'000'000; // over all of them

// An image a material uses: a file beside the glTF (`path`, relative to its
// folder, forward slashes, never leaving it) or one inside it (`embedded`:
// its index in the file's images; read_gltf_image gives its bytes).
struct ImportedImage {
    std::string path; // UTF-8
    i32 embedded = -1;
    bool empty() const { return path.empty() && embedded < 0; }
};

// A glTF material as the engine draws it: metallic-roughness factors (base
// colour linear, emissive times KHR_materials_emissive_strength) and the
// images of its maps, each read with the uv set and tiling of its colour map (the mesh's uvs).
struct ImportedMaterial {
    std::string name;
    Vec3 base_color{1.0f, 1.0f, 1.0f};
    float alpha = 1.0f; // not drawn yet
    // glTF's alphaMode MASK or BLEND (the base colour map's alpha says
    // where the surface is), MASK's alphaCutoff (0.5 when left out; BLEND
    // has none) and doubleSided. Importers of the file decide what to
    // make of them (the editor: cut-out parts, hair cards by the
    // material's name, clear shells left out).
    bool cut_out = false;
    bool blended = false;
    float alpha_cutoff = 0.5f;
    bool two_sided = false;
    // A plant's leaves, said by the file itself (a glTF material's extras "giant_leaves": true, as
    // tools/unreal/export_meshes.py writes for a foliage material), and how much of the light on
    // a leaf's far side comes through it ("giant_through", 0 to 1; 0: not said). The editor lights
    // a plant assembly's part of such a material from both sides as a crown and thins it far away
    // as leaves, without going by its name.
    bool leaves = false;
    float through = 0.0f;
    // The colour of the light through it, where the file gives one (glTF's
    // KHR_materials_diffuse_transmission): through_color (linear; may pass 1) times through_image's
    // colour (sRGB, over the colour map's uvs), the light on its far side that comes out of the
    // side seen. glTF parts a surface's light between its two faces where Unreal (whose leaves
    // tools/unreal/export_meshes.py writes so) adds the far side's to the near one's: here it is
    // twice the file's factor times its colour, Unreal's subsurface colour. Said: it wins over
    // `through` (an amount for a tint by the base colour).
    bool through_tinted = false;
    Vec3 through_color{1.0f, 1.0f, 1.0f};
    ImportedImage through_image;
    // Light through it (KHR_materials_transmission's factor, 0 to 1: glass at 1, as Blender writes
    // its glass and Principled BSDF's transmission), and whether it is a solid of glass with a
    // thickness (KHR_materials_volume's thickness factor, in the mesh's own units: a bottle, a lens)
    // rather than a thin sheet (a window pane, 0).
    float transmission = 0.0f;
    float thickness = 0.0f;
    float roughness = 1.0f;
    float metallic = 1.0f;
    bool says_metallic = false; // the file gives it a look at all (none: metallic is only glTF's default)
    Vec3 emissive{};
    bool names_emissive = false; // the file gives an emissive map: `emissive` scales it, and is not the whole surface's
    ImportedImage emissive_image;    // that map, when it could be had
    ImportedImage base_color_image;
    ImportedImage normal_image;
    ImportedImage roughness_metal_image; // glTF metallicRoughnessTexture: roughness G, metallic B
    bool names_roughness_metal = false;  // the file gives one (even if not read): its factors scale it
    ImportedImage occlusion_image;       // R
    // From an FBX (glTF has no place for them; the .glb an FBX becomes names them in its
    // material's extras "giant_roughness_image", "giant_metallic_image" and
    // "giant_opacity_image", by image index): a grey roughness image and a grey metalness image
    // of their own, and an opacity image apart from the colour map (grey: white is there).
    ImportedImage roughness_image;
    ImportedImage metallic_image;
    ImportedImage opacity_image;
    u64 triangles = 0;                   // of the mesh drawn with it
};

inline constexpr u16 k_default_material = 0xffff;

// Of 255: the weight a bone gives a vertex that puts the vertex in that bone's hull (SkinnedImport::hulls).
inline constexpr u8 k_bone_hull_share = 64;
// A joint's weight on a vertex that counts as its sharing that skin (a tenth).
inline constexpr u8 k_shared_weight = 26;

struct SkinnedImport {
    SkinnedTriangleMesh mesh;
    anim::Skeleton skeleton;
    std::vector<anim::Clip> clips; // names unique
    // Per joint: how far the vertices it moves lie from it when bound (0:
    // it moves none), for anim::pose_bounds.
    std::vector<float> joint_radius;
    // Hit shapes round the bones (anim::fit_capsules): what bullets meet.
    std::vector<anim::BoneCapsule> capsules;
    // Soft parts without bones (add_soft_parts: buttocks, belly, thighs), their morphs in `mesh`.
    std::vector<SoftPart> soft_parts;
    // The feet's (anim::find_reach_joints), each with its toes and heel (anim::fit_hull, the shin's skin under the ankle too): what a giant's foot
    // is to walk into, climb and stand on, flat under and sloping over the top as the foot is. Then every other bone's that has a capsule
    // (anim::fit_bone_hull, round the vertices it moves k_bone_hull_share or more of): her legs, body and arms as the skin is, to climb.
    std::vector<anim::BoneHull> hulls;
    // The feet's undersides (anim::fit_sole, the same skin as their hulls; shoes and all): what
    // their footprints are pressed by. One a foot that has one, left first.
    std::vector<anim::FootSole> soles;
};

struct ImportResult {
    TriangleMesh mesh;
    std::optional<SkinnedImport> skinned; // the file had a skin
    std::vector<std::string> warnings; // things that were skipped
    bool has_uvs = false;              // some primitive had texture coordinates (else all are 0)
    // A vertex has a colour painted on it that is not white. A skinned mesh keeps them
    // (SkinnedTriangleMesh::colors); one without a skin has nowhere to, and is drawn without.
    bool painted = false;
    // The file's materials that the shown meshes use, most triangles first
    // (a primitive without one uses glTF's default, which is not listed:
    // its triangles are counted apart).
    std::vector<ImportedMaterial> materials;
    u64 default_material_triangles = 0;
    // Each triangle's material, one per triangle of `mesh` (and of the
    // skinned mesh, whose triangles are the same in the same order): its
    // index in `materials`, or k_default_material for glTF's default. For
    // geometry::part_of, to draw each material's triangles with its look.
    std::vector<u16> triangle_materials;
    // Hair curves: the shown meshes' line primitives (a strip or loop is
    // one curve, a list's segments are joined where one starts on the
    // vertex, or at the very place, the last ended), each two or more
    // points, root first as the file orders them, in the file's space
    // where they stand at rest (a skinned mesh's own lines skinned to the
    // rest pose). Curves of no length are left out, and lines that cannot
    // be read are skipped with a warning. For geometry::groom_from_strands.
    // A file still needs triangles to be imported.
    std::vector<std::vector<Vec3>> curves;
    std::string error;                 // empty on success
    bool ok() const { return error.empty(); }
};

// Reads a .gltf (buffers resolved next to it, never outside its folder) or
// .glb file.
ImportResult import_gltf_file(const std::filesystem::path& path);

// Reads a .gltf or .glb for its animations (to add them to a character
// imported from another file, by joint name): as import_gltf_file when a
// shown mesh is skinned; else the file's skeleton and clips alone
// (`skinned` with an empty mesh, and `mesh` empty): its skin's joints (a
// skin no mesh uses; of several the one its animations move most, also where
// shown meshes have one each), else every node its
// animations move and every node above them. No triangles are needed.
ImportResult import_gltf_animations(const std::filesystem::path& path);
// Reads a .glb, or a .gltf whose buffers are embedded data URIs.
ImportResult import_gltf_memory(std::span<const u8> data);

// The bytes of image `index` inside a glTF file (a buffer view or a data
// URI; ImportedImage::embedded), reading the file again (for a worker that
// decodes it); of an .fbx, its texture file `index` kept inside it
// (read_fbx_image). False with why if it is not there or cannot be read.
bool read_gltf_image(const std::filesystem::path& file, u32 index, std::vector<u8>& out, std::string& error);
// The buffer files a glTF names (beside it, URIs decoded; data URIs left
// out, and any outside the file's folder, which are never read), to tell
// when images inside them change. Empty if it names none or cannot be read.
std::vector<std::filesystem::path> gltf_buffer_files(const std::filesystem::path& file);

} // namespace giant::geometry
